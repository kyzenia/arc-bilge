// bilge_gui.c
// https://github.com/kyzenia
//
// Bilge's window, made with GTK 4. The cipher itself is in bilge_core.c; this
// file only puts a face on it:
//   - one text box, with Paste, Copy and Clear
//   - seed and key fields that hide what you type (the eye button shows it)
//   - Encrypt and Decrypt, which run on a worker thread so the window keeps
//     responding during the half second Argon2id takes
//
// Safety choices:
//   - Nothing is written to disk and nothing goes over the network.
//   - The seed and key fields keep their text in memory that GTK wipes, and
//     it can't be copied out of them while it's hidden.
//   - No undo history and no emoji picker (it saves the emoji you pick), and
//     selecting text in the box doesn't offer it to other apps (the
//     "middle-click paste" selection on Linux).
//   - Plain text copied from Bilge (or a seed or key, once shown) is cleared
//     from the clipboard after 30 seconds, and when Bilge closes, unless
//     something else was copied since.
//     It's also marked so that clipboard history tools that honor the mark
//     skip it. Encrypted text is left alone: it's meant to be shared.
//   - Every copy of the text, seed and key that Bilge itself makes is wiped
//     before it's freed. (GTK's own copies inside the text box can't be.)
//   - Error messages never depend on whether the seed or key is right.

#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>

#include "bilge_core.h"

#define APP_ID "io.github.kyzenia.Bilge"
#define CLEAR_SECONDS 30

#define SEED_HELP "The seed must be a whole number of up to 4,000 digits, with an optional minus sign."
#define KEY_HELP "The key must be numbers with single dots between them, like 987.1.242 " \
                 "(up to 256 numbers of up to 18 digits)."

typedef struct {
    GtkWidget *window;
    GtkTextView *view;
    GtkTextBuffer *buffer;
    GtkWidget *placeholder;
    GtkWidget *seed, *key;
    GtkWidget *paste, *copy, *clear, *encrypt, *decrypt;
    GtkWidget *spinner, *status;
    BilgeResult ready;              // what bilge_init() said
    gboolean busy, closeWhenDone;
    gboolean holdsEncrypted;        // the box holds encrypted text Bilge just wrote
    gboolean settingText;           // Bilge is changing the box, not the user
    GdkContentProvider *copied;     // plain text Bilge put on the clipboard, or NULL
    GtkCssProvider *colors;         // the light or dark colors, whichever fits
    guint clearTimer;
} Bilge;

// One Encrypt or Decrypt, handed to the worker thread.
typedef struct {
    char *text, *seed, *key;        // copies, wiped by jobFree()
    size_t len;
    int decrypt;
    BilgeResult result;
    BilgeError err;
    char *out;
    size_t outLen;
} Job;

static void wipeFree(char *s) {
    if (!s) return;
    bilge_wipe(s, strlen(s));
    g_free(s);
}

/* ---------- small helpers ---------- */

typedef enum { NOTE, GOOD, BAD } Tone;

static void status(Bilge *b, Tone tone, const char *format, ...) G_GNUC_PRINTF(3, 4);
static void status(Bilge *b, Tone tone, const char *format, ...) {
    va_list args;
    va_start(args, format);
    char *message = g_strdup_vprintf(format, args);
    va_end(args);
    gtk_label_set_text(GTK_LABEL(b->status), message);
    g_free(message);
    gtk_widget_remove_css_class(b->status, "error");
    gtk_widget_remove_css_class(b->status, "success");
    gtk_widget_remove_css_class(b->status, "dim-label");
    gtk_widget_add_css_class(b->status, tone == BAD ? "error" : tone == GOOD ? "success" : "dim-label");
}

// All the text in the box, as a new string.
static char *boxText(Bilge *b) {
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(b->buffer, &start, &end);
    return gtk_text_buffer_get_text(b->buffer, &start, &end, TRUE);
}

static void setBoxText(Bilge *b, const char *text, gboolean encrypted) {
    b->settingText = TRUE;
    gtk_text_buffer_set_text(b->buffer, text, -1);
    b->settingText = FALSE;
    b->holdsEncrypted = encrypted;
    GtkTextIter start;
    gtk_text_buffer_get_start_iter(b->buffer, &start);
    gtk_text_buffer_place_cursor(b->buffer, &start);
}

static void onBoxChanged(GtkTextBuffer *buffer, Bilge *b) {
    if (!b->settingText) b->holdsEncrypted = FALSE;
    gtk_widget_set_visible(b->placeholder, gtk_text_buffer_get_char_count(buffer) == 0);
}

// Selects count characters of the box, starting offset characters in.
static void pointAt(Bilge *b, size_t offset, int count) {
    GtkTextIter start, end;
    gtk_text_buffer_get_iter_at_offset(b->buffer, &start, offset > G_MAXINT ? G_MAXINT : (int)offset);
    end = start;
    gtk_text_iter_forward_chars(&end, count);
    gtk_text_buffer_select_range(b->buffer, &start, &end);
    gtk_text_view_scroll_to_iter(b->view, &start, 0.1, FALSE, 0, 0);
    gtk_widget_grab_focus(GTK_WIDGET(b->view));
}

static void fieldError(Bilge *b, GtkWidget *field, const char *help) {
    gtk_widget_add_css_class(field, "error");
    gtk_widget_grab_focus(field);
    status(b, BAD, "%s", help);
}

static void onFieldChanged(GtkEditable *field, Bilge *b) {
    (void)b;
    gtk_widget_remove_css_class(GTK_WIDGET(field), "error");
}

static void setBusy(Bilge *b, gboolean on) {
    b->busy = on;
    if (on) gtk_widget_grab_focus(GTK_WIDGET(b->view));   // not on a field that's about to be disabled
    GtkWidget *widgets[] = {b->paste, b->copy, b->clear, b->encrypt, b->decrypt, b->seed, b->key};
    for (size_t i = 0; i < G_N_ELEMENTS(widgets); i++) gtk_widget_set_sensitive(widgets[i], !on);
    gtk_text_view_set_editable(b->view, !on);
    gtk_widget_set_visible(b->spinner, on);
    gtk_spinner_set_spinning(GTK_SPINNER(b->spinner), on);
}

/* ---------- the clipboard ---------- */

static GdkClipboard *clipboardOf(Bilge *b) {
    return gtk_widget_get_clipboard(b->window);
}

// Stops the timer and lets go of the last plain text copy, leaving the
// clipboard as it is.
static void forgetCopied(Bilge *b) {
    if (b->clearTimer) {
        g_source_remove(b->clearTimer);
        b->clearTimer = 0;
    }
    g_clear_object(&b->copied);
}

// Clears plain text that Bilge copied, if it's still on the clipboard.
static void clearCopied(Bilge *b) {
    if (b->copied) {
        GdkClipboard *clipboard = clipboardOf(b);
        if (gdk_clipboard_get_content(clipboard) == b->copied) gdk_clipboard_set_content(clipboard, NULL);
    }
    forgetCopied(b);
}

static gboolean onClearTimer(gpointer data) {
    Bilge *b = data;
    b->clearTimer = 0;
    gboolean ours = b->copied && gdk_clipboard_get_content(clipboardOf(b)) == b->copied;
    clearCopied(b);
    if (ours) status(b, NOTE, "Bilge cleared the copied text from the clipboard.");
    return G_SOURCE_REMOVE;
}

// A clipboard entry that carries no text, only a mark for clipboard tools.
static GdkContentProvider *mark(const char *type, const void *value, size_t size) {
    GBytes *bytes = g_bytes_new_static(value, size);
    GdkContentProvider *p = gdk_content_provider_new_for_bytes(type, bytes);
    g_bytes_unref(bytes);
    return p;
}

// Puts text on the clipboard. Encrypted text goes as it is; plain text gets
// marks that ask clipboard history tools to skip it, and is cleared again
// after CLEAR_SECONDS.
static void putOnClipboard(Bilge *b, const char *text, gboolean encrypted) {
    // The new copy replaces the old one in one step. (Emptying the clipboard
    // first and filling it right after breaks the second copy on X11.)
    forgetCopied(b);
    GdkClipboard *clipboard = clipboardOf(b);
    if (encrypted) {
        gdk_clipboard_set_text(clipboard, text);
        return;
    }
    static const guint32 no = 0;
    GdkContentProvider *parts[] = {
        gdk_content_provider_new_typed(G_TYPE_STRING, text),
#ifdef G_OS_WIN32
        // Windows: keep it out of clipboard history (Win+V) and cloud sync
        mark("ExcludeClipboardContentFromMonitorProcessing", &no, sizeof(no)),
        mark("CanIncludeInClipboardHistory", &no, sizeof(no)),
        mark("CanUploadToCloudClipboard", &no, sizeof(no)),
#else
        // Linux: the mark password managers use. Tools that look for it
        // (wl-paste --watch, so cliphist and the like) skip the copy. KDE's
        // clipboard also reads the mark's value, which GTK 4 won't hand out
        // (it only serves types with a "/"), so KDE may keep the copy.
        mark("x-kde-passwordManagerHint", "secret", 6),
#endif
    };
    (void)no;
    b->copied = gdk_content_provider_new_union(parts, G_N_ELEMENTS(parts));
    gdk_clipboard_set_content(clipboard, b->copied);
    b->clearTimer = g_timeout_add_seconds(CLEAR_SECONDS, onClearTimer, b);
}

static void onCopy(GtkButton *button, Bilge *b) {
    (void)button;
    char *text = boxText(b);
    if (*text == '\0') {
        status(b, NOTE, "There's no text to copy.");
    } else {
        putOnClipboard(b, text, b->holdsEncrypted);
        if (b->holdsEncrypted) status(b, NOTE, "Copied.");
        else status(b, NOTE, "Copied. Bilge clears it from the clipboard in %d seconds.", CLEAR_SECONDS);
    }
    wipeFree(text);
}

// Ctrl+C, Ctrl+X and the right-click menu in the box come here too, so a
// copied selection gets the same care as the Copy button.
static void copySelection(Bilge *b, gboolean cut) {
    GtkTextIter start, end;
    if (!gtk_text_buffer_get_selection_bounds(b->buffer, &start, &end)) return;
    char *text = gtk_text_buffer_get_text(b->buffer, &start, &end, TRUE);
    putOnClipboard(b, text, b->holdsEncrypted);
    if (!b->holdsEncrypted) status(b, NOTE, "Copied. Bilge clears it from the clipboard in %d seconds.", CLEAR_SECONDS);
    wipeFree(text);
    if (cut && gtk_text_view_get_editable(b->view)) gtk_text_buffer_delete_selection(b->buffer, TRUE, TRUE);
}

static void onViewCopy(GtkTextView *view, Bilge *b) {
    g_signal_stop_emission_by_name(view, "copy-clipboard");
    copySelection(b, FALSE);
}

static void onViewCut(GtkTextView *view, Bilge *b) {
    g_signal_stop_emission_by_name(view, "cut-clipboard");
    copySelection(b, TRUE);
}

// GTK offers selected text to other apps for middle-click pasting; not here.
// (GTK registers that when the box is realized and takes it back when it's
// unrealized, so it's put back, with nothing selected, just for that.)
static void onViewRealize(GtkWidget *view, Bilge *b) {
    gtk_text_buffer_remove_selection_clipboard(b->buffer, gtk_widget_get_primary_clipboard(view));
}

static void onViewUnrealize(GtkWidget *view, Bilge *b) {
    GtkTextIter start;
    gtk_text_buffer_get_start_iter(b->buffer, &start);
    gtk_text_buffer_select_range(b->buffer, &start, &start);
    gtk_text_buffer_add_selection_clipboard(b->buffer, gtk_widget_get_primary_clipboard(view));
}

static void onPasted(GObject *source, GAsyncResult *result, gpointer data) {
    Bilge *b = data;
    char *text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), result, NULL);
    if (b->window && !b->busy) {
        if (!text || *text == '\0') {
            status(b, NOTE, "There's no text to paste.");
        } else {
            setBoxText(b, text, FALSE);
            status(b, NOTE, "Pasted.");
        }
    }
    wipeFree(text);
}

static void onPaste(GtkButton *button, Bilge *b) {
    (void)button;
    gdk_clipboard_read_text_async(clipboardOf(b), NULL, onPasted, b);
}

static void onClear(GtkButton *button, Bilge *b) {
    (void)button;
    setBoxText(b, "", FALSE);
    status(b, NOTE, " ");
    gtk_widget_grab_focus(GTK_WIDGET(b->view));
}

/* ---------- encrypting and decrypting ---------- */

static void jobFree(gpointer data) {
    Job *job = data;
    if (job->text) {
        bilge_wipe(job->text, job->len);
        g_free(job->text);
    }
    wipeFree(job->seed);
    wipeFree(job->key);
    bilge_free(job->out);
    bilge_wipe(job, sizeof(*job));
    g_free(job);
}

// Runs on the worker thread.
static void jobRun(GTask *task, gpointer source, gpointer data, GCancellable *cancellable) {
    (void)source;
    (void)cancellable;
    Job *job = data;
    job->result = bilge_crypt(job->text, job->len, job->seed, job->key, job->decrypt,
                              &job->out, &job->outLen, &job->err);
    g_task_return_boolean(task, TRUE);
}

// How a character is named in messages.
static const char *nameOf(uint32_t cp, char buffer[16]) {
    if (cp == ' ') return "a space";
    if (cp == '\n' || cp == '\r') return "a line break";
    if (cp == '\t') return "a tab";
    g_snprintf(buffer, 16, "U+%04X", (unsigned)cp);
    return buffer;
}

// Back on the window's thread.
static void jobDone(GObject *source, GAsyncResult *result, gpointer data) {
    (void)source;
    Bilge *b = data;
    Job *job = g_task_get_task_data(G_TASK(result));
    setBusy(b, FALSE);
    if (b->closeWhenDone) {
        gtk_window_close(GTK_WINDOW(b->window));
        return;
    }

    const BilgeError *e = &job->err;
    char name[16];
    switch (job->result) {
    case BILGE_OK:
        setBoxText(b, job->out, !job->decrypt);
        status(b, GOOD, job->decrypt ? "Decrypted." : "Encrypted.");
        break;
    case BILGE_BAD_SEED:
        fieldError(b, b->seed, SEED_HELP);
        break;
    case BILGE_BAD_KEY:
        fieldError(b, b->key, KEY_HELP);
        break;
    case BILGE_BAD_UTF8:
        status(b, BAD, "Couldn't %s your text: it isn't valid text.", job->decrypt ? "decrypt" : "encrypt");
        break;
    case BILGE_BAD_CHAR:
        pointAt(b, e->offset, 1);
        status(b, BAD, "Couldn't encrypt: Bilge doesn't support the character %s (selected, line %llu, column %llu).",
               nameOf(e->badChar, name), e->line, e->column);
        break;
    case BILGE_NOT_PACKED:
        pointAt(b, e->offset, 1);
        status(b, BAD, "Couldn't decrypt: Bilge never writes %s (selected, line %llu, column %llu). "
               "Was the text changed while copying, or isn't it encrypted yet?",
               nameOf(e->badChar, name), e->line, e->column);
        break;
    case BILGE_DAMAGED:
        pointAt(b, e->offset, 1);
        status(b, BAD, "Couldn't decrypt: the text is damaged at line %llu, column %llu "
               "(a ※ there should be followed by another character).", e->line, e->column);
        break;
    case BILGE_NO_MEMORY:
        status(b, BAD, "Not enough free memory. Bilge needs about 300 MB. Close some apps and try again.");
        break;
    case BILGE_KDF_FAILED:
        status(b, BAD, "Argon2id failed, so nothing was changed. Try again.");
        break;
    case BILGE_BROKEN_LISTS:
        status(b, BAD, "Bilge's built-in character lists are broken. Please download Bilge again.");
        break;
    }
}

static void startJob(Bilge *b, int decrypt) {
    if (b->busy) return;
    if (b->ready != BILGE_OK) {
        status(b, BAD, "Bilge's built-in character lists are broken. Please download Bilge again.");
        return;
    }
    gtk_widget_remove_css_class(b->seed, "error");
    gtk_widget_remove_css_class(b->key, "error");
    const char *seed = gtk_editable_get_text(GTK_EDITABLE(b->seed));
    const char *key = gtk_editable_get_text(GTK_EDITABLE(b->key));

    // The same checks bilge_crypt() makes, but before the slow part.
    if (bilge_check_seed(seed) != BILGE_OK) {
        fieldError(b, b->seed, SEED_HELP);
        return;
    }
    if (bilge_check_key(key) != BILGE_OK) {
        fieldError(b, b->key, KEY_HELP);
        return;
    }

    Job *job = g_new0(Job, 1);
    job->text = boxText(b);
    job->len = strlen(job->text);
    if (job->len == 0) {
        status(b, NOTE, "There's no text to %s.", decrypt ? "decrypt" : "encrypt");
        jobFree(job);
        return;
    }
    job->seed = g_strdup(seed);
    job->key = g_strdup(key);
    job->decrypt = decrypt;

    setBusy(b, TRUE);
    status(b, NOTE, decrypt ? "Decrypting…" : "Encrypting…");
    GTask *task = g_task_new(NULL, NULL, jobDone, b);
    g_task_set_task_data(task, job, jobFree);
    g_task_run_in_thread(task, jobRun);
    g_object_unref(task);
}

static void onEncrypt(GtkButton *button, Bilge *b) {
    (void)button;
    startJob(b, 0);
}

static void onDecrypt(GtkButton *button, Bilge *b) {
    (void)button;
    startJob(b, 1);
}

/* ---------- the window ---------- */

static gboolean onCloseRequest(GtkWindow *window, Bilge *b) {
    (void)window;
    if (b->busy) {              // let the job finish, so its memory gets wiped
        b->closeWhenDone = TRUE;
        return TRUE;
    }
    clearCopied(b);             // copied plain text doesn't outlive Bilge
    setBoxText(b, "", FALSE);
    return FALSE;
}

static void onDestroy(GtkWidget *window, Bilge *b) {
    (void)window;
    b->window = NULL;
}

#ifndef G_OS_WIN32
/* ---------- adding Bilge to the app menu (Linux) ---------- */

// The Linux download is one file you can run from anywhere. "Add to App
// Menu" (or "bilge --install") makes it a proper app for you alone, with no
// root needed, by the freedesktop.org rules every Linux desktop follows:
//   ~/.local/bin/bilge                                      a copy of the program
//   ~/.local/share/applications/io.github.kyzenia.Bilge.desktop             the menu entry
//   ~/.local/share/icons/hicolor/NxN/apps/io.github.kyzenia.Bilge.png       the icon
// The menu entry is named after the app ID, which is how GNOME and KDE match
// a window to its entry (for the icon in the dock and Alt+Tab). "Remove from
// App Menu" (or "bilge --uninstall") deletes exactly these files again.

static const int ICON_SIZES[] = {16, 24, 32, 48, 64, 128, 256};

static char *binPath(void) {
    return g_build_filename(g_get_home_dir(), ".local", "bin", "bilge", NULL);
}

static char *desktopPath(void) {
    return g_build_filename(g_get_user_data_dir(), "applications", APP_ID ".desktop", NULL);
}

static char *iconPath(int size, const char *kind, const char *name) {
    char *dir = g_strdup_printf("%dx%d", size, size);
    char *file = g_strconcat(name, ".png", NULL);
    char *path = g_build_filename(g_get_user_data_dir(), "icons", "hicolor", dir, kind, file, NULL);
    g_free(file);
    g_free(dir);
    return path;
}

static gboolean menuEntryExists(void) {
    char *path = desktopPath();
    gboolean exists = g_file_test(path, G_FILE_TEST_EXISTS);
    g_free(path);
    return exists;
}

// Whether the file at path is a copy of this app (any version): it has the
// app ID inside. Another program called "bilge" in ~/.local/bin (the old
// command-line Bilge, say) is never replaced or deleted.
static gboolean isOurs(const char *path) {
    char *bytes = NULL;
    gsize len = 0;
    if (!g_file_get_contents(path, &bytes, &len, NULL)) return FALSE;
    static const char id[] = APP_ID;
    const size_t n = sizeof(id) - 1;
    gboolean found = FALSE;
    for (const char *p = bytes; !found && len >= n && (gsize)(p - bytes) <= len - n; p++) {
        p = memchr(p, id[0], len - n + 1 - (gsize)(p - bytes));
        if (!p) break;
        found = memcmp(p, id, n) == 0;
    }
    g_free(bytes);
    return found;
}

// A path as a desktop entry's Exec line wants it: in double quotes, with ",
// `, $ and \ escaped by a backslash, that backslash escaped once more for
// the file, and % doubled.
static char *execQuoted(const char *path) {
    GString *s = g_string_new("\"");
    for (const char *p = path; *p; p++) {
        if (*p == '\\') g_string_append(s, "\\\\\\\\");       // a backslash: four in the file
        else if (strchr("\"`$", *p)) g_string_append_printf(s, "\\\\%c", *p);
        else if (*p == '%') g_string_append(s, "%%");
        else g_string_append_c(s, *p);
    }
    g_string_append_c(s, '"');
    return g_string_free(s, FALSE);
}

// Runs a helper that refreshes the desktop's caches, if it's there. Nothing
// depends on it: desktops also notice the new files on their own.
static void refresh(const char *program, const char *dir) {
    char *found = g_find_program_in_path(program);
    if (!found) return;
    char *argv[] = {found, (char *)dir, NULL};
    g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                 NULL, NULL, NULL, NULL, NULL, NULL);
    g_free(found);
}

static gboolean writeFile(const char *path, const void *data, gsize len, int mode, GError **error) {
    char *dir = g_path_get_dirname(path);
    int ok = g_mkdir_with_parents(dir, 0755);
    g_free(dir);
    if (ok != 0) {
        int e = errno;
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(e), "%s", g_strerror(e));
        return FALSE;
    }
    // Written to a new file next to it, then renamed over it, so a copy of
    // the program that's running right now keeps working.
    if (!g_file_set_contents_full(path, data, (gssize)len, G_FILE_SET_CONTENTS_CONSISTENT, mode, error))
        return FALSE;
    return TRUE;
}

// Returns NULL on success, or why it failed (free it with g_free()).
// *where gets the program's new path.
static char *installForMe(char **where) {
    GError *error = NULL;
    char *message = NULL;
    char *target = binPath(), *desktop = desktopPath();
    *where = g_strdup(target);

    // The menu entry can't hold a path with a line break or other control
    // character in it.
    for (const char *p = target; *p; p++) {
        if ((unsigned char)*p < 0x20 || *p == 0x7f) {
            g_set_error(&error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "your home folder's path has a control character in it");
            goto failed;
        }
    }

    // 1. The program itself, unless this already is that copy.
    char *self = g_file_read_link("/proc/self/exe", &error);
    if (!self) goto failed;
    char *realTarget = realpath(target, NULL);
    gboolean same = realTarget && strcmp(realTarget, self) == 0;
    free(realTarget);
    GStatBuf st;
    if (!same && g_lstat(target, &st) == 0 && !isOurs(target)) {
        g_set_error(&error, G_FILE_ERROR, G_FILE_ERROR_EXIST,
                    "%s is another program, not Bilge. Move or rename it first", target);
        g_free(self);
        goto failed;
    }
    if (!same) {
        char *bytes = NULL;
        gsize len = 0;
        // Read through /proc/self/exe itself: that works even if the file
        // this was started from has been moved, replaced or deleted since.
        gboolean ok = g_file_get_contents("/proc/self/exe", &bytes, &len, &error) &&
                      writeFile(target, bytes, len, 0755, &error);
        g_free(bytes);
        if (!ok) {
            g_free(self);
            goto failed;
        }
    }
    g_free(self);

    // 2. The icons, from the copies built into the program.
    for (size_t i = 0; i < G_N_ELEMENTS(ICON_SIZES); i++) {
        int n = ICON_SIZES[i];
        char *res = g_strdup_printf("/io/github/kyzenia/Bilge/icons/%dx%d/apps/" APP_ID ".png", n, n);
        GBytes *png = g_resources_lookup_data(res, G_RESOURCE_LOOKUP_FLAGS_NONE, &error);
        g_free(res);
        if (!png) goto failed;
        gsize len = 0;
        const void *data = g_bytes_get_data(png, &len);
        char *path = iconPath(n, "apps", APP_ID);
        gboolean ok = writeFile(path, data, len, 0644, &error);
        g_free(path);
        g_bytes_unref(png);
        if (!ok) goto failed;
    }

    // 3. The menu entry, pointing at the copy by its full path (so it works
    // even where ~/.local/bin isn't on the PATH).
    char *exec = execQuoted(target);
    char *entry = g_strdup_printf(
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Bilge\n"
        "GenericName=Text Encryption\n"
        "Comment=Encrypt and decrypt text with your own seed and key\n"
        "Exec=%s\n"
        "Icon=" APP_ID "\n"
        "Terminal=false\n"
        "Categories=Utility;\n"
        "Keywords=encrypt;decrypt;cipher;text;\n"
        "StartupNotify=true\n"
        "StartupWMClass=bilge\n", exec);
    gboolean ok = writeFile(desktop, entry, strlen(entry), 0644, &error);
    g_free(entry);
    g_free(exec);
    if (!ok) goto failed;

    char *apps = g_path_get_dirname(desktop);
    refresh("update-desktop-database", apps);
    g_free(apps);
    char *hicolor = g_build_filename(g_get_user_data_dir(), "icons", "hicolor", NULL);
    char *index = g_build_filename(hicolor, "index.theme", NULL);
    if (g_file_test(index, G_FILE_TEST_EXISTS)) refresh("gtk-update-icon-cache", hicolor);
    g_free(index);
    g_free(hicolor);
    g_free(target);
    g_free(desktop);
    return NULL;

failed:
    message = g_strdup(error ? error->message : "unknown error");
    g_clear_error(&error);
    g_free(target);
    g_free(desktop);
    return message;
}

static int removeIfThere(const char *path, GString *problems) {
    if (g_remove(path) == 0 || errno == ENOENT) return 0;
    if (problems->len) g_string_append(problems, "; ");
    g_string_append_printf(problems, "%s: %s", path, g_strerror(errno));
    return -1;
}

// Returns NULL on success, or what couldn't be removed (free it with g_free()).
static char *uninstallForMe(void) {
    GString *problems = g_string_new(NULL);
    char *path = desktopPath();
    removeIfThere(path, problems);
    g_free(path);
    for (size_t i = 0; i < G_N_ELEMENTS(ICON_SIZES); i++) {
        path = iconPath(ICON_SIZES[i], "apps", APP_ID);
        removeIfThere(path, problems);
        g_free(path);
    }
    path = binPath();
    GStatBuf st;
    if (g_lstat(path, &st) == 0 && !isOurs(path)) {
        if (problems->len) g_string_append(problems, "; ");
        g_string_append_printf(problems, "%s was left alone: it's another program, not Bilge", path);
    } else {
        removeIfThere(path, problems);
    }
    g_free(path);
    char *apps = g_build_filename(g_get_user_data_dir(), "applications", NULL);
    refresh("update-desktop-database", apps);
    g_free(apps);
    if (problems->len == 0) {
        g_string_free(problems, TRUE);
        return NULL;
    }
    return g_string_free(problems, FALSE);
}

// Shows "Add to App Menu" or "Remove from App Menu", whichever fits.
static void updateInstallActions(void) {
    GApplication *app = g_application_get_default();
    if (!app) return;
    gboolean there = menuEntryExists();
    g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "install")), !there);
    g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(app), "uninstall")), there);
}

static void onInstall(GSimpleAction *action, GVariant *parameter, gpointer data) {
    (void)action;
    (void)parameter;
    Bilge *b = data;
    char *where = NULL;
    char *problem = installForMe(&where);
    if (problem) status(b, BAD, "Couldn't add Bilge to your app menu: %s", problem);
    else status(b, GOOD, "Added Bilge to your app menu. It runs from %s now, so you can delete the file you downloaded.", where);
    g_free(problem);
    g_free(where);
    updateInstallActions();
}

static void onUninstall(GSimpleAction *action, GVariant *parameter, gpointer data) {
    (void)action;
    (void)parameter;
    Bilge *b = data;
    char *problem = uninstallForMe();
    if (problem) status(b, BAD, "Couldn't remove everything: %s", problem);
    else status(b, GOOD, "Removed Bilge from your app menu, with its copy in ~/.local/bin.");
    g_free(problem);
    updateInstallActions();
}

// "bilge --install" and "bilge --uninstall", for a terminal.
static int onLocalOptions(GApplication *app, GVariantDict *options, gpointer data) {
    (void)app;
    (void)data;
    if (g_variant_dict_contains(options, "install")) {
        char *where = NULL;
        char *problem = installForMe(&where);
        if (problem) g_printerr("Couldn't add Bilge to your app menu: %s\n", problem);
        else g_print("Added Bilge to your app menu. It runs from %s now.\n", where);
        int rc = problem ? 1 : 0;
        g_free(problem);
        g_free(where);
        return rc;
    }
    if (g_variant_dict_contains(options, "uninstall")) {
        char *problem = uninstallForMe();
        if (problem) g_printerr("Couldn't remove everything: %s\n", problem);
        else g_print("Removed Bilge from your app menu, with its copy in ~/.local/bin.\n");
        int rc = problem ? 1 : 0;
        g_free(problem);
        return rc;
    }
    return -1;                  // go on and open the window
}
#endif

static void onAbout(GSimpleAction *action, GVariant *parameter, gpointer data) {
    (void)action;
    (void)parameter;
    Bilge *b = data;
    static const char *authors[] = {"kyzenia", NULL};
    static const char *builtWith[] = {
        "Argon2 reference code by Daniel Dinu, Dmitry Khovratovich, Jean-Philippe Aumasson "
        "and Samuel Neves (CC0 / Apache 2.0)",
        "xoshiro256** and splitmix64 by David Blackman and Sebastiano Vigna",
        "GTK https://gtk.org",
        NULL
    };
    GtkWidget *about = gtk_about_dialog_new();
    GtkAboutDialog *d = GTK_ABOUT_DIALOG(about);
    gtk_about_dialog_set_program_name(d, "Bilge");
    gtk_about_dialog_set_version(d, BILGE_VERSION);
    gtk_about_dialog_set_comments(d, "Text encryption with your own seed and key.\nNothing leaves your computer.");
    gtk_about_dialog_set_website(d, "https://github.com/kyzenia/arc-bilge");
    gtk_about_dialog_set_website_label(d, "Source code");
    gtk_about_dialog_set_copyright(d, "© 2026 kyzenia");
    gtk_about_dialog_set_license_type(d, GTK_LICENSE_MIT_X11);
    gtk_about_dialog_set_authors(d, authors);
    gtk_about_dialog_add_credit_section(d, "Built with", builtWith);
    gtk_about_dialog_set_logo_icon_name(d, APP_ID);
    if (b->window) gtk_window_set_transient_for(GTK_WINDOW(about), GTK_WINDOW(b->window));
    gtk_window_set_modal(GTK_WINDOW(about), TRUE);
    gtk_window_present(GTK_WINDOW(about));
}

static void onQuit(GSimpleAction *action, GVariant *parameter, gpointer data) {
    (void)action;
    (void)parameter;
    Bilge *b = data;
    if (b->window) gtk_window_close(GTK_WINDOW(b->window));
}

static const char *CSS =
    "textview.box { font-size: 1.1em; }\n"
    ".placeholder { padding: 10px 13px; }\n"
    "entry.error:focus-within { outline-color: rgba(204, 0, 0, 0.5); }\n";

// The Android app's colors (Material 3 steel gray, the same on every
// computer) instead of GTK's blue: Encrypt is filled with the main color,
// Decrypt is the softer "tonal" one. One set for light windows, one for dark.
static const char *COLORS_LIGHT =
    "button.suggested-action:not(:disabled) { color: #FFFFFF; border-color: #47545C; background-image: image(#536068); }\n"
    "button.suggested-action:hover:not(:disabled) { background-image: image(#5E6B73); }\n"
    "button.suggested-action:active:not(:disabled) { background-image: image(#47545C); }\n"
    "button.tonal:not(:disabled) { color: #40484C; border-color: #C9D1D6; background-image: image(#DCE4E9); }\n"
    "button.tonal:hover:not(:disabled) { background-image: image(#D2DADF); }\n"
    "button.tonal:active:not(:disabled) { background-image: image(#C6CED3); }\n"
    "entry:focus-within:not(.error), button:focus-visible { outline-color: rgba(83, 96, 104, 0.5); }\n"
    "text > selection:focus-within { background-color: rgba(83, 96, 104, 0.3); }\n"
    "label.success { color: #536068; }\n";

static const char *COLORS_DARK =
    "button.suggested-action:not(:disabled) { color: #253239; border-color: #A9B8C0; background-image: image(#BAC9D1); }\n"
    "button.suggested-action:hover:not(:disabled) { background-image: image(#C6D3DA); }\n"
    "button.suggested-action:active:not(:disabled) { background-image: image(#A9B8C0); }\n"
    "button.tonal:not(:disabled) { color: #DCE4E9; border-color: #4C5458; background-image: image(#40484C); }\n"
    "button.tonal:hover:not(:disabled) { background-image: image(#4A5256); }\n"
    "button.tonal:active:not(:disabled) { background-image: image(#363E42); }\n"
    "entry:focus-within:not(.error), button:focus-visible { outline-color: rgba(186, 201, 209, 0.5); }\n"
    "text > selection:focus-within { background-color: rgba(186, 201, 209, 0.3); }\n"
    "label.success { color: #BAC9D1; }\n";

static void loadCss(GtkCssProvider *provider, const char *css) {
#if GTK_CHECK_VERSION(4, 12, 0)
    gtk_css_provider_load_from_string(provider, css);
#else
    gtk_css_provider_load_from_data(provider, css, -1);
#endif
}

// Whether GTK draws the window dark (the system's dark mode, or a dark theme).
static gboolean drawnDark(void) {
    GtkSettings *settings = gtk_settings_get_default();
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(settings), "gtk-interface-color-scheme")) {
        int scheme = 0;                         // GTK 4.20 and later
        g_object_get(settings, "gtk-interface-color-scheme", &scheme, NULL);
        if (scheme == 2) return TRUE;           // GTK_INTERFACE_COLOR_SCHEME_DARK
    }
    gboolean dark = FALSE;
    char *theme = NULL;
    g_object_get(settings, "gtk-application-prefer-dark-theme", &dark, "gtk-theme-name", &theme, NULL);
    const char *forced = g_getenv("GTK_THEME");
    char *names = g_ascii_strdown(theme ? theme : "", -1);
    char *forcedLower = g_ascii_strdown(forced ? forced : "", -1);
    if (strstr(names, "dark") || strstr(forcedLower, "dark")) dark = TRUE;
    g_free(names);
    g_free(forcedLower);
    g_free(theme);
    return dark;
}

static void onThemeChanged(GtkSettings *settings, GParamSpec *pspec, Bilge *b) {
    (void)settings;
    (void)pspec;
    loadCss(b->colors, drawnDark() ? COLORS_DARK : COLORS_LIGHT);
}

static GtkWidget *flatButton(const char *label, GCallback callback, Bilge *b) {
    GtkWidget *button = gtk_button_new_with_mnemonic(label);
    gtk_widget_add_css_class(button, "flat");
    g_signal_connect(button, "clicked", callback, b);
    return button;
}

// Copying from the seed or key field. While a field is hidden, GTK refuses
// to copy it at all; once the eye button shows it, a copy gets the same care
// as copied plain text.
static void copyField(GtkText *text, Bilge *b, gboolean cut) {
    if (!gtk_text_get_visibility(text)) return;          // hidden: GTK's own refusal runs
    g_signal_stop_emission_by_name(text, cut ? "cut-clipboard" : "copy-clipboard");
    int start, end;
    if (!gtk_editable_get_selection_bounds(GTK_EDITABLE(text), &start, &end)) return;
    char *chars = gtk_editable_get_chars(GTK_EDITABLE(text), start, end);
    putOnClipboard(b, chars, FALSE);
    status(b, NOTE, "Copied. Bilge clears it from the clipboard in %d seconds.", CLEAR_SECONDS);
    wipeFree(chars);
    if (cut && gtk_editable_get_editable(GTK_EDITABLE(text))) gtk_editable_delete_selection(GTK_EDITABLE(text));
}

static void onFieldCopy(GtkText *text, Bilge *b) { copyField(text, b, FALSE); }
static void onFieldCut(GtkText *text, Bilge *b) { copyField(text, b, TRUE); }

static GtkWidget *field(const char *placeholder, Bilge *b) {
    GtkWidget *entry = gtk_password_entry_new();
    gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(entry), TRUE);
    g_object_set(entry, "placeholder-text", placeholder, NULL);
    gtk_editable_set_enable_undo(GTK_EDITABLE(entry), FALSE);
    gtk_widget_set_hexpand(entry, TRUE);
    g_signal_connect(entry, "changed", G_CALLBACK(onFieldChanged), b);
    GtkEditable *inner = gtk_editable_get_delegate(GTK_EDITABLE(entry));
    if (GTK_IS_TEXT(inner)) {
        GtkText *text = GTK_TEXT(inner);
        // No emoji picker here either (it saves picked emoji to GTK's settings).
        gtk_text_set_input_hints(text, gtk_text_get_input_hints(text) | GTK_INPUT_HINT_NO_EMOJI);
        g_signal_connect(text, "copy-clipboard", G_CALLBACK(onFieldCopy), b);
        g_signal_connect(text, "cut-clipboard", G_CALLBACK(onFieldCut), b);
    }
    return entry;
}

static void buildWindow(GtkApplication *app, Bilge *b) {
    GdkDisplay *display = gdk_display_get_default();
    GtkCssProvider *css = gtk_css_provider_new();
    loadCss(css, CSS);
    gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
    b->colors = gtk_css_provider_new();
    onThemeChanged(NULL, NULL, b);
    gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(b->colors),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    GtkSettings *settings = gtk_settings_get_for_display(display);
    g_signal_connect(settings, "notify::gtk-application-prefer-dark-theme", G_CALLBACK(onThemeChanged), b);
    g_signal_connect(settings, "notify::gtk-theme-name", G_CALLBACK(onThemeChanged), b);
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(settings), "gtk-interface-color-scheme"))
        g_signal_connect(settings, "notify::gtk-interface-color-scheme", G_CALLBACK(onThemeChanged), b);

    // The app icon (the Android app's B), built in from icons/ by build.sh.
    gtk_window_set_default_icon_name(APP_ID);

    b->window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(b->window), "Bilge");
    gtk_window_set_default_size(GTK_WINDOW(b->window), 640, 620);
    g_signal_connect(b->window, "close-request", G_CALLBACK(onCloseRequest), b);
    g_signal_connect(b->window, "destroy", G_CALLBACK(onDestroy), b);

    // Header bar with a menu: About and Quit.
    GtkWidget *header = gtk_header_bar_new();
    GMenu *menu = g_menu_new();
#ifndef G_OS_WIN32
    // Only one of these shows: the one that fits.
    for (int i = 0; i < 2; i++) {
        GMenuItem *mi = g_menu_item_new(i == 0 ? "Add to App Menu" : "Remove from App Menu",
                                        i == 0 ? "app.install" : "app.uninstall");
        g_menu_item_set_attribute(mi, "hidden-when", "s", "action-disabled");
        g_menu_append_item(menu, mi);
        g_object_unref(mi);
    }
#endif
    g_menu_append(menu, "About Bilge", "app.about");
    g_menu_append(menu, "Quit", "app.quit");
    GtkWidget *menuButton = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menuButton), "open-menu-symbolic");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menuButton), G_MENU_MODEL(menu));
    gtk_widget_set_tooltip_text(menuButton, "Menu");
    g_object_unref(menu);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), menuButton);
    gtk_window_set_titlebar(GTK_WINDOW(b->window), header);

    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(page, 18);
    gtk_widget_set_margin_bottom(page, 18);
    gtk_widget_set_margin_start(page, 18);
    gtk_widget_set_margin_end(page, 18);
    gtk_window_set_child(GTK_WINDOW(b->window), page);

    // The text box, with a hint while it's empty.
    b->view = GTK_TEXT_VIEW(gtk_text_view_new());
    b->buffer = gtk_text_view_get_buffer(b->view);
    gtk_text_buffer_set_enable_undo(b->buffer, FALSE);
    gtk_text_view_set_wrap_mode(b->view, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(b->view, 12);
    gtk_text_view_set_right_margin(b->view, 12);
    gtk_text_view_set_top_margin(b->view, 10);
    gtk_text_view_set_bottom_margin(b->view, 10);
    // No emoji picker: it would save the emoji you pick to GTK's settings.
    gtk_text_view_set_input_hints(b->view, GTK_INPUT_HINT_NO_SPELLCHECK | GTK_INPUT_HINT_PRIVATE |
                                           GTK_INPUT_HINT_NO_EMOJI);
    gtk_widget_add_css_class(GTK_WIDGET(b->view), "box");
    gtk_accessible_update_property(GTK_ACCESSIBLE(b->view), GTK_ACCESSIBLE_PROPERTY_LABEL, "Text", -1);
    g_signal_connect(b->buffer, "changed", G_CALLBACK(onBoxChanged), b);
    g_signal_connect(b->view, "copy-clipboard", G_CALLBACK(onViewCopy), b);
    g_signal_connect(b->view, "cut-clipboard", G_CALLBACK(onViewCut), b);
    g_signal_connect_after(b->view, "realize", G_CALLBACK(onViewRealize), b);
    g_signal_connect(b->view, "unrealize", G_CALLBACK(onViewUnrealize), b);

    GtkWidget *scroller = gtk_scrolled_window_new();
    gtk_scrolled_window_set_has_frame(GTK_SCROLLED_WINDOW(scroller), TRUE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), GTK_WIDGET(b->view));
    gtk_widget_set_vexpand(scroller, TRUE);
    gtk_widget_set_size_request(scroller, -1, 180);

    b->placeholder = gtk_label_new("Paste or type your text here");
    gtk_widget_add_css_class(b->placeholder, "dim-label");
    gtk_widget_add_css_class(b->placeholder, "placeholder");
    gtk_widget_set_halign(b->placeholder, GTK_ALIGN_START);
    gtk_widget_set_valign(b->placeholder, GTK_ALIGN_START);
    gtk_widget_set_can_target(b->placeholder, FALSE);

    GtkWidget *overlay = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(overlay), scroller);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), b->placeholder);
    gtk_box_append(GTK_BOX(page), overlay);

    // Paste, Copy, Clear under the box.
    GtkWidget *tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_halign(tools, GTK_ALIGN_END);
    b->paste = flatButton("_Paste", G_CALLBACK(onPaste), b);
    b->copy = flatButton("_Copy", G_CALLBACK(onCopy), b);
    b->clear = flatButton("C_lear", G_CALLBACK(onClear), b);
    gtk_box_append(GTK_BOX(tools), b->paste);
    gtk_box_append(GTK_BOX(tools), b->copy);
    gtk_box_append(GTK_BOX(tools), b->clear);
    gtk_box_append(GTK_BOX(page), tools);

    // Seed and key.
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    GtkWidget *seedLabel = gtk_label_new_with_mnemonic("_Seed");
    GtkWidget *keyLabel = gtk_label_new_with_mnemonic("_Key");
    gtk_widget_set_halign(seedLabel, GTK_ALIGN_END);
    gtk_widget_set_halign(keyLabel, GTK_ALIGN_END);
    b->seed = field("A whole number", b);
    b->key = field("Like 987.1.242", b);
    gtk_label_set_mnemonic_widget(GTK_LABEL(seedLabel), b->seed);
    gtk_label_set_mnemonic_widget(GTK_LABEL(keyLabel), b->key);
    gtk_accessible_update_relation(GTK_ACCESSIBLE(b->seed), GTK_ACCESSIBLE_RELATION_LABELLED_BY, seedLabel, NULL, -1);
    gtk_accessible_update_relation(GTK_ACCESSIBLE(b->key), GTK_ACCESSIBLE_RELATION_LABELLED_BY, keyLabel, NULL, -1);
    gtk_grid_attach(GTK_GRID(grid), seedLabel, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), b->seed, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), keyLabel, 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), b->key, 1, 1, 1, 1);
    gtk_box_append(GTK_BOX(page), grid);

    // Encrypt and Decrypt.
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_set_homogeneous(GTK_BOX(actions), TRUE);
    b->encrypt = gtk_button_new_with_mnemonic("_Encrypt");
    b->decrypt = gtk_button_new_with_mnemonic("_Decrypt");
    gtk_widget_add_css_class(b->encrypt, "suggested-action");
    gtk_widget_add_css_class(b->decrypt, "tonal");
    g_signal_connect(b->encrypt, "clicked", G_CALLBACK(onEncrypt), b);
    g_signal_connect(b->decrypt, "clicked", G_CALLBACK(onDecrypt), b);
    gtk_box_append(GTK_BOX(actions), b->encrypt);
    gtk_box_append(GTK_BOX(actions), b->decrypt);
    gtk_box_append(GTK_BOX(page), actions);

    // A spinner and one line of news.
    GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    b->spinner = gtk_spinner_new();
    gtk_widget_set_visible(b->spinner, FALSE);
    gtk_widget_set_valign(b->spinner, GTK_ALIGN_START);
    b->status = gtk_label_new(" ");
    gtk_label_set_wrap(GTK_LABEL(b->status), TRUE);
    gtk_label_set_xalign(GTK_LABEL(b->status), 0);
    gtk_widget_set_hexpand(b->status, TRUE);
    gtk_accessible_update_property(GTK_ACCESSIBLE(b->status), GTK_ACCESSIBLE_PROPERTY_LABEL, "Status", -1);
    gtk_box_append(GTK_BOX(line), b->spinner);
    gtk_box_append(GTK_BOX(line), b->status);
    gtk_box_append(GTK_BOX(page), line);

    if (b->ready != BILGE_OK) {
        status(b, BAD, "Bilge's built-in character lists are broken. Please download Bilge again.");
        gtk_widget_set_sensitive(b->encrypt, FALSE);
        gtk_widget_set_sensitive(b->decrypt, FALSE);
    }
    gtk_widget_grab_focus(GTK_WIDGET(b->view));
}

static void onActivate(GtkApplication *app, Bilge *b) {
    if (!b->window) buildWindow(app, b);
    gtk_window_present(GTK_WINDOW(b->window));
}

static void onShutdown(GApplication *app, Bilge *b) {
    (void)app;
    if (b->window) clearCopied(b);
    if (b->clearTimer) g_source_remove(b->clearTimer);
    b->clearTimer = 0;
    g_clear_object(&b->copied);
}

int main(int argc, char **argv) {
    static Bilge bilge;
    bilge.ready = bilge_init();

#ifdef G_OS_WIN32
    // GTK's settings schemas ship next to bilge.exe, in case any part of GTK
    // reads its settings (without them, GTK stops the program).
    char *base = g_win32_get_package_installation_directory_of_module(NULL);
    char *schemas = g_build_filename(base, "share", "glib-2.0", "schemas", NULL);
    g_setenv("GSETTINGS_SCHEMA_DIR", schemas, TRUE);
    g_free(schemas);
    g_free(base);
#endif

    GtkApplication *app = gtk_application_new(APP_ID, G_APPLICATION_NON_UNIQUE);
    static const GActionEntry actions[] = {
        {"about", onAbout, NULL, NULL, NULL, {0}},
        {"quit", onQuit, NULL, NULL, NULL, {0}},
#ifndef G_OS_WIN32
        {"install", onInstall, NULL, NULL, NULL, {0}},
        {"uninstall", onUninstall, NULL, NULL, NULL, {0}},
#endif
    };
    g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), &bilge);
#ifndef G_OS_WIN32
    updateInstallActions();
    g_application_add_main_option(G_APPLICATION(app), "install", 0, 0, G_OPTION_ARG_NONE,
                                  "Add Bilge to your app menu (copies it to ~/.local/bin)", NULL);
    g_application_add_main_option(G_APPLICATION(app), "uninstall", 0, 0, G_OPTION_ARG_NONE,
                                  "Remove Bilge from your app menu again", NULL);
    g_signal_connect(app, "handle-local-options", G_CALLBACK(onLocalOptions), NULL);
#endif
    static const char *quitKeys[] = {"<Control>q", NULL};
    gtk_application_set_accels_for_action(app, "app.quit", quitKeys);
    g_signal_connect(app, "activate", G_CALLBACK(onActivate), &bilge);
    g_signal_connect(app, "shutdown", G_CALLBACK(onShutdown), &bilge);
    int rc = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return rc;
}
