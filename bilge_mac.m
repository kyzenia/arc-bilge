// bilge_mac.m
// https://github.com/kyzenia
//
// Bilge's window on macOS, made with AppKit (Cocoa). The cipher itself is in
// bilge_core.c, the same file Linux, Windows and Android use, so the
// encrypted text is the same everywhere. This file only puts a face on it,
// the same face as on the other systems:
//   - one text box, with Paste, Copy and Clear
//   - seed and key fields that hide what you type (the eye button shows it)
//   - Encrypt and Decrypt, which run on a worker thread so the window keeps
//     responding during the half second Argon2id takes
//
// Safety choices:
//   - Nothing is written to disk and nothing goes over the network. The
//     window isn't restored after a restart (macOS would save its state).
//   - The seed and key fields are macOS password fields while hidden: other
//     apps can't read the keyboard while you type in them, and their text
//     can't be copied.
//   - No undo history, spell checking, autocorrect, text predictions or
//     Writing Tools in the box or the fields (they'd send or save your text),
//     and the right-click menu only has Cut, Copy, Paste and Select All (no
//     Share, Services, Look Up or Translate).
//   - Plain text copied from Bilge (or a seed or key, once shown) is marked
//     so clipboard managers that honor the marks (nspasteboard.org) skip it,
//     stays on this Mac (no Universal Clipboard), and is cleared after 30
//     seconds, and when Bilge closes, unless something else was copied since.
//     Encrypted text is left alone: it's meant to be shared.
//   - Every copy of the text, seed and key that Bilge itself makes in C is
//     wiped before it's freed. (The copies AppKit keeps in its strings can't
//     be wiped; they go when Bilge closes.)
//   - Error messages never depend on whether the seed or key is right.

#import <Cocoa/Cocoa.h>
#include <stdlib.h>
#include <string.h>

#include "bilge_core.h"

#define CLEAR_SECONDS 30

static NSString *const SEED_HELP =
    @"The seed must be a whole number of up to 4,000 digits, with an optional minus sign.";
static NSString *const KEY_HELP =
    @"The key must be numbers with single dots between them, like 987.1.242 "
    @"(up to 256 numbers of up to 18 digits).";

// Marks for clipboard managers (https://nspasteboard.org): "concealed" means
// a password-like secret, "transient" means don't keep it in any history.
static NSPasteboardType const CONCEALED = @"org.nspasteboard.ConcealedType";
static NSPasteboardType const TRANSIENT = @"org.nspasteboard.TransientType";

/* ---------- colors ---------- */

// The Android app's colors (Material 3 steel gray), one set for light
// windows and one for dark, like the Linux and Windows apps.
static NSColor *hex(unsigned rgb) {
    return [NSColor colorWithSRGBRed:((rgb >> 16) & 0xFF) / 255.0 green:((rgb >> 8) & 0xFF) / 255.0
                                blue:(rgb & 0xFF) / 255.0 alpha:1];
}

static BOOL isDark(NSAppearance *appearance) {
    NSAppearanceName name = [appearance bestMatchFromAppearancesWithNames:@[NSAppearanceNameAqua,
                                                                            NSAppearanceNameDarkAqua]];
    return [name isEqualToString:NSAppearanceNameDarkAqua];
}

// The "success" color of the status line.
static NSColor *steel(void) {
    return [NSColor colorWithName:@"BilgeSteel" dynamicProvider:^NSColor *(NSAppearance *a) {
        return isDark(a) ? hex(0xBAC9D1) : hex(0x536068);
    }];
}

// A rounded button filled with one of those colors: Encrypt is filled with
// the main color, Decrypt with the softer "tonal" one.
@interface FilledButton : NSButton
@property(nonatomic) BOOL tonal;
- (void)refresh;
@end

@implementation FilledButton

- (instancetype)initWithTitle:(NSString *)title tonal:(BOOL)tonal target:(id)target action:(SEL)action {
    if ((self = [super initWithFrame:NSZeroRect])) {
        _tonal = tonal;
        self.title = title;
        self.target = target;
        self.action = action;
        self.bordered = NO;
        ((NSButtonCell *)self.cell).highlightsBy = NSNoCellMask;   // the fill shows the press instead
        self.translatesAutoresizingMaskIntoConstraints = NO;
        [self.heightAnchor constraintEqualToConstant:36].active = YES;
        [self refresh];
    }
    return self;
}

- (BOOL)dark { return isDark(self.effectiveAppearance); }

- (CGFloat)alpha { return self.enabled ? 1 : 0.38; }

- (void)drawRect:(NSRect)dirty {
    BOOL dark = [self dark], pressed = self.cell.highlighted;
    unsigned fill = self.tonal ? (pressed ? (dark ? 0x363E42 : 0xC6CED3) : (dark ? 0x40484C : 0xDCE4E9))
                               : (pressed ? (dark ? 0xA9B8C0 : 0x47545C) : (dark ? 0xBAC9D1 : 0x536068));
    [[hex(fill) colorWithAlphaComponent:[self alpha]] setFill];
    CGFloat r = NSHeight(self.bounds) / 2;
    [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:r yRadius:r] fill];
    [super drawRect:dirty];
}

// The title, in the color that goes with the fill.
- (void)refresh {
    BOOL dark = [self dark];
    unsigned text = self.tonal ? (dark ? 0xDCE4E9 : 0x40484C) : (dark ? 0x253239 : 0xFFFFFF);
    NSMutableParagraphStyle *centered = [[NSMutableParagraphStyle alloc] init];
    centered.alignment = NSTextAlignmentCenter;
    self.attributedTitle = [[NSAttributedString alloc] initWithString:self.title attributes:@{
        NSForegroundColorAttributeName: [hex(text) colorWithAlphaComponent:[self alpha]],
        NSFontAttributeName: [NSFont systemFontOfSize:14 weight:NSFontWeightMedium],
        NSParagraphStyleAttributeName: centered,
    }];
    self.needsDisplay = YES;
}

- (void)setEnabled:(BOOL)enabled {
    [super setEnabled:enabled];
    [self refresh];
}

- (void)viewDidChangeEffectiveAppearance {
    [super viewDidChangeEffectiveAppearance];
    [self refresh];
}

@end

// A label that clicks go through (the hint over the empty text box).
@interface HintLabel : NSTextField
@end

@implementation HintLabel
- (NSView *)hitTest:(NSPoint)point { (void)point; return nil; }
@end

/* ---------- text views that copy with care ---------- */

@protocol Guard
- (void)copyText:(NSString *)text from:(NSTextView *)view;
@end

// The text box, and the editor of a shown seed or key field: copying goes
// through Bilge (so plain text gets the marks and the timer), nothing can be
// dragged out, and the right-click menu has nothing that sends text away.
@interface GuardedTextView : NSTextView
@property(nonatomic, weak) id<Guard> guard;
@end

@implementation GuardedTextView

- (NSString *)selectedText {
    NSMutableString *text = [NSMutableString string];
    for (NSValue *v in self.selectedRanges) {
        NSRange r = v.rangeValue;
        if (r.length) [text appendString:[self.string substringWithRange:r]];
    }
    return text;
}

- (void)copy:(id)sender {
    (void)sender;
    NSString *text = [self selectedText];
    if (text.length) [self.guard copyText:text from:self];
}

- (void)cut:(id)sender {
    NSString *text = [self selectedText];
    if (!text.length) return;
    [self copy:sender];
    if (self.isEditable) [self delete:sender];
}

- (BOOL)dragSelectionWithEvent:(NSEvent *)event offset:(NSSize)offset slideBack:(BOOL)slide {
    (void)event;
    (void)offset;
    (void)slide;
    return NO;
}

- (NSMenu *)menuForEvent:(NSEvent *)event {
    (void)event;
    NSMenu *menu = [[NSMenu alloc] init];
    [menu addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@""];
    [menu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@""];
    [menu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@""];
    [menu addItem:[NSMenuItem separatorItem]];
    [menu addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@""];
    return menu;
}

// Services (the app menu's, or Writing Tools) get nothing from here.
- (id)validRequestorForSendType:(NSPasteboardType)sendType returnType:(NSPasteboardType)returnType {
    (void)sendType;
    (void)returnType;
    return nil;
}

@end

// Turns off everything that could change, save or send what's typed.
static void quiet(NSTextView *view) {
    view.richText = NO;
    view.importsGraphics = NO;
    view.allowsUndo = NO;
    view.usesFontPanel = NO;
    view.usesRuler = NO;
    view.continuousSpellCheckingEnabled = NO;
    view.grammarCheckingEnabled = NO;
    view.automaticSpellingCorrectionEnabled = NO;
    view.automaticQuoteSubstitutionEnabled = NO;
    view.automaticDashSubstitutionEnabled = NO;
    view.automaticTextReplacementEnabled = NO;
    view.automaticLinkDetectionEnabled = NO;
    view.automaticDataDetectionEnabled = NO;
    view.smartInsertDeleteEnabled = NO;
    view.automaticTextCompletionEnabled = NO;
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 140000
    if (@available(macOS 14.0, *)) view.inlinePredictionType = NSTextInputTraitTypeNo;
#endif
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
    if (@available(macOS 15.0, *)) view.writingToolsBehavior = NSWritingToolsBehaviorNone;
#endif
}

/* ---------- a seed or key field with an eye button ---------- */

@interface SecretField : NSView
@property(nonatomic, strong) NSSecureTextField *secure;
@property(nonatomic, strong) NSTextField *plain;
@property(nonatomic, strong) NSButton *eye;
@property(nonatomic, copy) NSString *text;
@property(nonatomic, readonly) NSTextField *active;
@end

@implementation SecretField

- (instancetype)initWithPlaceholder:(NSString *)placeholder label:(NSString *)label {
    if ((self = [super initWithFrame:NSZeroRect])) {
        self.translatesAutoresizingMaskIntoConstraints = NO;
        _secure = [[NSSecureTextField alloc] initWithFrame:NSZeroRect];
        _plain = [[NSTextField alloc] initWithFrame:NSZeroRect];
        for (NSTextField *f in @[_secure, _plain]) {
            f.placeholderString = placeholder;
            f.translatesAutoresizingMaskIntoConstraints = NO;
            f.font = [NSFont systemFontOfSize:14];
            f.usesSingleLineMode = YES;
            f.cell.scrollable = YES;
            f.cell.wraps = NO;
            f.accessibilityLabel = label;
            f.automaticTextCompletionEnabled = NO;
            [self addSubview:f];
            [NSLayoutConstraint activateConstraints:@[
                [f.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
                [f.topAnchor constraintEqualToAnchor:self.topAnchor],
                [f.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
            ]];
        }
        _plain.hidden = YES;
        _eye = [NSButton buttonWithImage:[NSImage imageWithSystemSymbolName:@"eye"
                                                    accessibilityDescription:@"Show"]
                                  target:self action:@selector(toggle:)];
        _eye.bordered = NO;
        _eye.translatesAutoresizingMaskIntoConstraints = NO;
        _eye.toolTip = @"Show";
        [self addSubview:_eye];
        [NSLayoutConstraint activateConstraints:@[
            [_secure.trailingAnchor constraintEqualToAnchor:_eye.leadingAnchor constant:-6],
            [_plain.trailingAnchor constraintEqualToAnchor:_eye.leadingAnchor constant:-6],
            [_eye.trailingAnchor constraintEqualToAnchor:self.trailingAnchor],
            [_eye.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
            [_eye.widthAnchor constraintEqualToConstant:24],
        ]];
    }
    return self;
}

- (NSTextField *)active { return self.plain.hidden ? self.secure : self.plain; }

- (NSString *)text { return self.active.stringValue; }

- (void)setText:(NSString *)text {
    self.secure.stringValue = text;
    self.plain.stringValue = self.plain.hidden ? @"" : text;
}

- (void)toggle:(id)sender {
    (void)sender;
    BOOL show = self.plain.hidden;
    NSTextField *from = self.active, *to = show ? self.plain : self.secure;
    BOOL focused = from.currentEditor != nil;
    to.stringValue = from.stringValue;
    from.stringValue = @"";                 // only one field holds the text
    from.hidden = YES;
    to.hidden = NO;
    self.eye.image = [NSImage imageWithSystemSymbolName:show ? @"eye.slash" : @"eye"
                               accessibilityDescription:show ? @"Hide" : @"Show"];
    self.eye.toolTip = show ? @"Hide" : @"Show";
    if (focused) [self.window makeFirstResponder:to];
}

- (void)setEnabled:(BOOL)enabled {
    self.secure.enabled = enabled;
    self.plain.enabled = enabled;
    self.eye.enabled = enabled;
}

- (void)focus { [self.window makeFirstResponder:self.active]; }

@end

/* ---------- the app ---------- */

@interface Bilge : NSObject <NSApplicationDelegate, NSWindowDelegate, NSTextViewDelegate, NSTextFieldDelegate, Guard>
@property(nonatomic, strong) NSWindow *window;
@property(nonatomic, strong) GuardedTextView *box;
@property(nonatomic, strong) GuardedTextView *fieldEditor;   // for a shown seed or key
@property(nonatomic, strong) HintLabel *placeholder;
@property(nonatomic, strong) SecretField *seed, *key;
@property(nonatomic, strong) NSTextField *seedLabel, *keyLabel;
@property(nonatomic, strong) NSButton *paste, *copier, *clear;
@property(nonatomic, strong) FilledButton *encrypt, *decrypt;
@property(nonatomic, strong) NSProgressIndicator *spinner;
@property(nonatomic, strong) NSTextField *status;
@property(nonatomic) BilgeResult ready;
@property(nonatomic) BOOL busy, closeWhenDone, quitWhenDone;
@property(nonatomic) BOOL holdsEncrypted;      // the box holds encrypted text Bilge just wrote
@property(nonatomic) BOOL settingText;         // Bilge is changing the box, not the user
@property(nonatomic) NSInteger copiedChange;   // the clipboard's change count after our plain copy, or -1
@property(nonatomic, strong) NSTimer *clearTimer;
@end

typedef enum { NOTE, GOOD, BAD } Tone;

// A NUL-terminated copy of a string's UTF-8 that can be wiped.
static char *cCopy(NSString *s, size_t *len) {
    const char *utf8 = s.UTF8String ? s.UTF8String : "";
    size_t n = strlen(utf8);
    char *copy = malloc(n + 1);
    if (copy) memcpy(copy, utf8, n + 1);
    if (len) *len = n;
    return copy;
}

static void wipeFree(char *s) {
    if (!s) return;
    bilge_wipe(s, strlen(s));
    free(s);
}

// How a character is named in messages.
static NSString *nameOf(uint32_t cp) {
    if (cp == ' ') return @"a space";
    if (cp == '\n' || cp == '\r') return @"a line break";
    if (cp == '\t') return @"a tab";
    return [NSString stringWithFormat:@"U+%04X", (unsigned)cp];
}

// The engine counts characters; NSString counts UTF-16 units. The range of
// count characters, starting offset characters in.
static NSRange unitsOf(NSString *s, size_t offset, size_t count) {
    NSUInteger i = 0, n = s.length;
    for (size_t c = 0; c < offset && i < n; c++)
        i += (CFStringIsSurrogateHighCharacter([s characterAtIndex:i]) && i + 1 < n) ? 2 : 1;
    NSUInteger start = i;
    for (size_t c = 0; c < count && i < n; c++)
        i += (CFStringIsSurrogateHighCharacter([s characterAtIndex:i]) && i + 1 < n) ? 2 : 1;
    return NSMakeRange(start, i - start);
}

@implementation Bilge

/* ---------- small helpers ---------- */

- (void)say:(Tone)tone text:(NSString *)text {
    self.status.stringValue = text;
    self.status.textColor = tone == BAD ? NSColor.systemRedColor
                          : tone == GOOD ? steel() : NSColor.secondaryLabelColor;
}

- (void)setBoxText:(NSString *)text encrypted:(BOOL)encrypted {
    self.settingText = YES;
    self.box.string = text;
    self.settingText = NO;
    self.holdsEncrypted = encrypted;
    self.box.selectedRange = NSMakeRange(0, 0);
    [self.box scrollRangeToVisible:NSMakeRange(0, 0)];
    self.placeholder.hidden = text.length > 0;
}

- (void)textDidChange:(NSNotification *)note {
    if (note.object != self.box) return;
    if (!self.settingText) self.holdsEncrypted = NO;
    self.placeholder.hidden = self.box.string.length > 0;
}

// Selects count characters of the box, starting offset characters in.
- (void)pointAt:(size_t)offset count:(size_t)count {
    NSRange r = unitsOf(self.box.string, offset, count);
    self.box.selectedRange = r;
    [self.box scrollRangeToVisible:r];
    [self.window makeFirstResponder:self.box];
}

- (void)field:(SecretField *)field error:(NSString *)help {
    (field == self.seed ? self.seedLabel : self.keyLabel).textColor = NSColor.systemRedColor;
    [field focus];
    [self say:BAD text:help];
}

- (void)controlTextDidChange:(NSNotification *)note {
    NSTextField *f = note.object;
    if (f == self.seed.secure || f == self.seed.plain) self.seedLabel.textColor = NSColor.labelColor;
    if (f == self.key.secure || f == self.key.plain) self.keyLabel.textColor = NSColor.labelColor;
}

- (void)showBusy:(BOOL)on {
    self.busy = on;
    if (on) [self.window makeFirstResponder:self.box];   // not a field that's about to be disabled
    for (NSButton *b in @[self.paste, self.copier, self.clear, self.encrypt, self.decrypt]) b.enabled = !on;
    self.seed.enabled = !on;
    self.key.enabled = !on;
    self.box.editable = !on;
    if (on) [self.spinner startAnimation:nil];
    else [self.spinner stopAnimation:nil];
}

/* ---------- the clipboard ---------- */

// Stops the timer and lets go of the last plain text copy, leaving the
// clipboard as it is.
- (void)forgetCopied {
    [self.clearTimer invalidate];
    self.clearTimer = nil;
    self.copiedChange = -1;
}

- (BOOL)copiedStillThere {
    return self.copiedChange >= 0 && NSPasteboard.generalPasteboard.changeCount == self.copiedChange;
}

// Clears plain text that Bilge copied, if it's still on the clipboard.
- (BOOL)clearCopied {
    BOOL ours = [self copiedStillThere];
    if (ours) [NSPasteboard.generalPasteboard clearContents];
    [self forgetCopied];
    return ours;
}

- (void)onClearTimer:(NSTimer *)timer {
    (void)timer;
    self.clearTimer = nil;
    if ([self clearCopied]) [self say:NOTE text:@"Bilge cleared the copied text from the clipboard."];
}

// Puts text on the clipboard. Encrypted text goes as it is; plain text gets
// the marks, stays on this Mac, and is cleared again after CLEAR_SECONDS.
- (void)putOnClipboard:(NSString *)text encrypted:(BOOL)encrypted {
    [self forgetCopied];
    NSPasteboard *pb = NSPasteboard.generalPasteboard;
    if (encrypted) {
        [pb clearContents];
        [pb setString:text forType:NSPasteboardTypeString];
        return;
    }
    // Not to the user's other Apple devices (Universal Clipboard).
    [pb prepareForNewContentsWithOptions:NSPasteboardContentsCurrentHostOnly];
    [pb declareTypes:@[NSPasteboardTypeString, CONCEALED, TRANSIENT] owner:nil];
    [pb setString:text forType:NSPasteboardTypeString];
    [pb setString:@"" forType:CONCEALED];
    [pb setString:@"" forType:TRANSIENT];
    self.copiedChange = pb.changeCount;
    self.clearTimer = [NSTimer scheduledTimerWithTimeInterval:CLEAR_SECONDS target:self
                                                     selector:@selector(onClearTimer:) userInfo:nil repeats:NO];
}

- (void)copyText:(NSString *)text from:(NSTextView *)view {
    BOOL encrypted = view == self.box && self.holdsEncrypted;
    [self putOnClipboard:text encrypted:encrypted];
    if (!encrypted)
        [self say:NOTE text:[NSString stringWithFormat:@"Copied. Bilge clears it from the clipboard in %d seconds.",
                                                       CLEAR_SECONDS]];
}

- (void)onCopy:(id)sender {
    (void)sender;
    NSString *text = self.box.string;
    if (!text.length) {
        [self say:NOTE text:@"There's no text to copy."];
        return;
    }
    [self copyText:text from:self.box];
    if (self.holdsEncrypted) [self say:NOTE text:@"Copied."];
}

- (void)onPaste:(id)sender {
    (void)sender;
    if (self.busy) return;
    NSString *text = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString];
    if (!text.length) {
        [self say:NOTE text:@"There's no text to paste."];
        return;
    }
    [self setBoxText:text encrypted:NO];
    [self say:NOTE text:@"Pasted."];
}

- (void)onClear:(id)sender {
    (void)sender;
    [self setBoxText:@"" encrypted:NO];
    [self say:NOTE text:@" "];
    [self.window makeFirstResponder:self.box];
}

// A shown seed or key field edits with a GuardedTextView, so its copies get
// the same care. (A hidden one keeps macOS's own password editor.)
- (id)windowWillReturnFieldEditor:(NSWindow *)window toObject:(id)client {
    (void)window;
    if (client == self.seed.plain || client == self.key.plain) {
        if (!self.fieldEditor) {
            self.fieldEditor = [[GuardedTextView alloc] initWithFrame:NSZeroRect];
            self.fieldEditor.fieldEditor = YES;
            self.fieldEditor.guard = self;
            quiet(self.fieldEditor);
        }
        return self.fieldEditor;
    }
    return nil;
}

/* ---------- encrypting and decrypting ---------- */

- (void)run:(int)decrypt {
    if (self.busy) return;
    if (self.ready != BILGE_OK) {
        [self say:BAD text:@"Bilge's built-in character lists are broken. Please download Bilge again."];
        return;
    }
    self.seedLabel.textColor = NSColor.labelColor;
    self.keyLabel.textColor = NSColor.labelColor;
    char *seed = cCopy(self.seed.text, NULL), *key = cCopy(self.key.text, NULL);
    size_t len = 0;
    char *text = cCopy(self.box.string, &len);
    if (!seed || !key || !text) {
        wipeFree(seed);
        wipeFree(key);
        wipeFree(text);
        [self say:BAD text:@"Not enough free memory. Bilge needs about 300 MB. Close some apps and try again."];
        return;
    }

    // The same checks bilge_crypt() makes, but before the slow part.
    NSString *problem = nil;
    SecretField *bad = nil;
    if (bilge_check_seed(seed) != BILGE_OK) problem = SEED_HELP, bad = self.seed;
    else if (bilge_check_key(key) != BILGE_OK) problem = KEY_HELP, bad = self.key;
    if (problem || len == 0) {
        wipeFree(seed);
        wipeFree(key);
        wipeFree(text);
        if (problem) [self field:bad error:problem];
        else [self say:NOTE text:decrypt ? @"There's no text to decrypt." : @"There's no text to encrypt."];
        return;
    }

    [self showBusy:YES];
    [self say:NOTE text:decrypt ? @"Decrypting…" : @"Encrypting…"];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        char *out = NULL;
        size_t outLen = 0;
        BilgeError err = {0};
        BilgeResult result = bilge_crypt(text, len, seed, key, decrypt, &out, &outLen, &err);
        bilge_wipe(text, len);
        free(text);
        wipeFree(seed);
        wipeFree(key);
        dispatch_async(dispatch_get_main_queue(), ^{
            [self done:result decrypt:decrypt out:out err:err];
            bilge_free(out);
        });
    });
}

// Back on the window's thread.
- (void)done:(BilgeResult)result decrypt:(int)decrypt out:(const char *)out err:(BilgeError)e {
    [self showBusy:NO];
    if (self.quitWhenDone) {
        [NSApp replyToApplicationShouldTerminate:YES];
        return;
    }
    if (self.closeWhenDone) {
        [self.window close];
        return;
    }
    NSString *what = decrypt ? @"decrypt" : @"encrypt";
    switch (result) {
    case BILGE_OK: {
        NSString *text = [NSString stringWithUTF8String:out];
        if (!text) {                    // can't happen: the engine writes valid UTF-8
            [self say:BAD text:@"Bilge's built-in character lists are broken. Please download Bilge again."];
            break;
        }
        [self setBoxText:text encrypted:!decrypt];
        [self say:GOOD text:decrypt ? @"Decrypted." : @"Encrypted."];
        break;
    }
    case BILGE_BAD_SEED:
        [self field:self.seed error:SEED_HELP];
        break;
    case BILGE_BAD_KEY:
        [self field:self.key error:KEY_HELP];
        break;
    case BILGE_BAD_UTF8:
        [self say:BAD text:[NSString stringWithFormat:@"Couldn't %@ your text: it isn't valid text.", what]];
        break;
    case BILGE_BAD_CHAR:
        [self pointAt:e.offset count:1];
        [self say:BAD text:[NSString stringWithFormat:
            @"Couldn't encrypt: Bilge doesn't support the character %@ (selected, line %llu, column %llu).",
            nameOf(e.badChar), e.line, e.column]];
        break;
    case BILGE_NOT_PACKED:
        [self pointAt:e.offset count:1];
        [self say:BAD text:[NSString stringWithFormat:
            @"Couldn't decrypt: Bilge never writes %@ (selected, line %llu, column %llu). "
            @"Was the text changed while copying, or isn't it encrypted yet?", nameOf(e.badChar), e.line, e.column]];
        break;
    case BILGE_DAMAGED:
        [self pointAt:e.offset count:1];
        [self say:BAD text:[NSString stringWithFormat:
            @"Couldn't decrypt: the text is damaged at line %llu, column %llu "
            @"(a ※ there should be followed by another character).", e.line, e.column]];
        break;
    case BILGE_NO_MEMORY:
        [self say:BAD text:@"Not enough free memory. Bilge needs about 300 MB. Close some apps and try again."];
        break;
    case BILGE_KDF_FAILED:
        [self say:BAD text:@"Argon2id failed, so nothing was changed. Try again."];
        break;
    case BILGE_BROKEN_LISTS:
        [self say:BAD text:@"Bilge's built-in character lists are broken. Please download Bilge again."];
        break;
    }
}

- (void)onEncrypt:(id)sender { (void)sender; [self run:0]; }
- (void)onDecrypt:(id)sender { (void)sender; [self run:1]; }

/* ---------- closing ---------- */

- (BOOL)windowShouldClose:(NSWindow *)window {
    (void)window;
    if (self.busy) {                    // let the job finish, so its memory gets wiped
        self.closeWhenDone = YES;
        return NO;
    }
    return YES;
}

- (void)windowWillClose:(NSNotification *)note {
    (void)note;
    [self clearCopied];                 // copied plain text doesn't outlive Bilge
    [self setBoxText:@"" encrypted:NO];
    self.seed.text = @"";
    self.key.text = @"";
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app {
    (void)app;
    return YES;
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)app {
    (void)app;
    if (self.busy) {
        self.quitWhenDone = YES;
        return NSTerminateLater;
    }
    return NSTerminateNow;
}

- (void)applicationWillTerminate:(NSNotification *)note {
    (void)note;
    [self clearCopied];
}

// (Bilge's window isn't restored at all: see buildWindow. This only stops
// macOS from warning about it.)
- (BOOL)applicationSupportsSecureRestorableState:(NSApplication *)app {
    (void)app;
    return YES;
}

/* ---------- the menus ---------- */

- (void)onAbout:(id)sender {
    (void)sender;
    NSString *credits =
        @"Text encryption with your own seed and key.\nNothing leaves your computer.\n\n"
        @"Built with:\n"
        @"Argon2 reference code by Daniel Dinu, Dmitry Khovratovich, Jean-Philippe Aumasson "
        @"and Samuel Neves (CC0 / Apache 2.0)\n"
        @"xoshiro256** and splitmix64 by David Blackman and Sebastiano Vigna\n\n"
        @"MIT License\nhttps://github.com/kyzenia/arc-bilge";
    NSMutableParagraphStyle *centered = [[NSMutableParagraphStyle alloc] init];
    centered.alignment = NSTextAlignmentCenter;
    NSMutableAttributedString *text = [[NSMutableAttributedString alloc] initWithString:credits attributes:@{
        NSFontAttributeName: [NSFont systemFontOfSize:11],
        NSForegroundColorAttributeName: NSColor.labelColor,
        NSParagraphStyleAttributeName: centered,
    }];
    NSRange link = [credits rangeOfString:@"https://github.com/kyzenia/arc-bilge"];
    [text addAttribute:NSLinkAttributeName value:[NSURL URLWithString:@"https://github.com/kyzenia/arc-bilge"]
                 range:link];
    [NSApp orderFrontStandardAboutPanelWithOptions:@{
        NSAboutPanelOptionApplicationName: @"Bilge",
        NSAboutPanelOptionApplicationVersion: @BILGE_VERSION,
        NSAboutPanelOptionVersion: @"",
        NSAboutPanelOptionCredits: text,
    }];
}

static NSMenuItem *item(NSMenu *menu, NSString *title, SEL action, NSString *key, NSEventModifierFlags mods) {
    NSMenuItem *i = [menu addItemWithTitle:title action:action keyEquivalent:key];
    i.keyEquivalentModifierMask = mods;
    return i;
}

- (void)buildMenus {
    NSMenu *bar = [[NSMenu alloc] init];
    const NSEventModifierFlags cmd = NSEventModifierFlagCommand;

    NSMenu *app = [[NSMenu alloc] initWithTitle:@"Bilge"];
    item(app, @"About Bilge", @selector(onAbout:), @"", 0).target = self;
    [app addItem:[NSMenuItem separatorItem]];
    item(app, @"Hide Bilge", @selector(hide:), @"h", cmd);
    item(app, @"Hide Others", @selector(hideOtherApplications:), @"h", cmd | NSEventModifierFlagOption);
    item(app, @"Show All", @selector(unhideAllApplications:), @"", 0);
    [app addItem:[NSMenuItem separatorItem]];
    item(app, @"Quit Bilge", @selector(terminate:), @"q", cmd);
    [bar addItemWithTitle:@"Bilge" action:nil keyEquivalent:@""].submenu = app;

    // Without an Edit menu, ⌘C, ⌘V and the like do nothing on a Mac.
    NSMenu *edit = [[NSMenu alloc] initWithTitle:@"Edit"];
    item(edit, @"Cut", @selector(cut:), @"x", cmd);
    item(edit, @"Copy", @selector(copy:), @"c", cmd);
    item(edit, @"Paste", @selector(paste:), @"v", cmd);
    item(edit, @"Select All", @selector(selectAll:), @"a", cmd);
    [bar addItemWithTitle:@"Edit" action:nil keyEquivalent:@""].submenu = edit;

    NSMenu *text = [[NSMenu alloc] initWithTitle:@"Text"];
    item(text, @"Encrypt", @selector(onEncrypt:), @"e", cmd).target = self;
    item(text, @"Decrypt", @selector(onDecrypt:), @"d", cmd).target = self;
    [text addItem:[NSMenuItem separatorItem]];
    item(text, @"Paste Over the Text", @selector(onPaste:), @"v", cmd | NSEventModifierFlagShift).target = self;
    item(text, @"Copy All the Text", @selector(onCopy:), @"c", cmd | NSEventModifierFlagShift).target = self;
    item(text, @"Clear", @selector(onClear:), @"k", cmd).target = self;
    [bar addItemWithTitle:@"Text" action:nil keyEquivalent:@""].submenu = text;

    NSMenu *window = [[NSMenu alloc] initWithTitle:@"Window"];
    item(window, @"Minimize", @selector(performMiniaturize:), @"m", cmd);
    item(window, @"Zoom", @selector(performZoom:), @"", 0);
    item(window, @"Close", @selector(performClose:), @"w", cmd);
    [bar addItemWithTitle:@"Window" action:nil keyEquivalent:@""].submenu = window;
    NSApp.windowsMenu = window;

    NSApp.mainMenu = bar;
}

- (BOOL)validateMenuItem:(NSMenuItem *)menuItem {
    SEL a = menuItem.action;
    if (a == @selector(onEncrypt:) || a == @selector(onDecrypt:) || a == @selector(onPaste:) ||
        a == @selector(onCopy:) || a == @selector(onClear:))
        return !self.busy;
    return YES;
}

/* ---------- the window ---------- */

static NSButton *flatButton(NSString *title, id target, SEL action) {
    NSButton *b = [NSButton buttonWithTitle:title target:target action:action];
    b.bezelStyle = NSBezelStyleRecessed;
    b.showsBorderOnlyWhileMouseInside = YES;
    return b;
}

static NSTextField *label(NSString *text) {
    NSTextField *l = [NSTextField labelWithString:text];
    l.font = [NSFont systemFontOfSize:14];
    l.alignment = NSTextAlignmentRight;
    return l;
}

- (void)buildWindow {
    self.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 640, 620)
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                        NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                                backing:NSBackingStoreBuffered defer:NO];
    self.window.title = @"Bilge";
    self.window.delegate = self;
    self.window.restorable = NO;
    self.window.releasedWhenClosed = NO;
    self.window.contentMinSize = NSMakeSize(420, 440);
    [self.window center];
    NSView *page = self.window.contentView;

    // The text box, with a hint while it's empty.
    NSScrollView *scroller = [[NSScrollView alloc] initWithFrame:NSZeroRect];
    scroller.hasVerticalScroller = YES;
    scroller.borderType = NSBezelBorder;
    scroller.translatesAutoresizingMaskIntoConstraints = NO;
    NSSize size = scroller.contentSize;
    self.box = [[GuardedTextView alloc] initWithFrame:NSMakeRect(0, 0, size.width, size.height)];
    self.box.guard = self;
    self.box.delegate = self;
    quiet(self.box);
    self.box.font = [NSFont systemFontOfSize:15];
    self.box.textContainerInset = NSMakeSize(8, 10);
    self.box.minSize = NSMakeSize(0, 0);
    self.box.maxSize = NSMakeSize(CGFLOAT_MAX, CGFLOAT_MAX);
    self.box.verticallyResizable = YES;
    self.box.horizontallyResizable = NO;
    self.box.autoresizingMask = NSViewWidthSizable;
    self.box.textContainer.widthTracksTextView = YES;
    self.box.accessibilityLabel = @"Text";
    scroller.documentView = self.box;

    self.placeholder = [HintLabel labelWithString:@"Paste or type your text here"];
    self.placeholder.font = [NSFont systemFontOfSize:15];
    self.placeholder.textColor = NSColor.placeholderTextColor;
    self.placeholder.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:scroller];
    [page addSubview:self.placeholder];

    // Paste, Copy, Clear under the box.
    self.paste = flatButton(@"Paste", self, @selector(onPaste:));
    self.copier = flatButton(@"Copy", self, @selector(onCopy:));
    self.clear = flatButton(@"Clear", self, @selector(onClear:));
    NSStackView *tools = [NSStackView stackViewWithViews:@[self.paste, self.copier, self.clear]];
    tools.spacing = 6;
    tools.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:tools];

    // Seed and key.
    self.seedLabel = label(@"Seed");
    self.keyLabel = label(@"Key");
    self.seed = [[SecretField alloc] initWithPlaceholder:@"A whole number" label:@"Seed"];
    self.key = [[SecretField alloc] initWithPlaceholder:@"Like 987.1.242" label:@"Key"];
    for (NSTextField *f in @[self.seed.secure, self.seed.plain, self.key.secure, self.key.plain]) f.delegate = self;
    NSGridView *grid = [NSGridView gridViewWithViews:@[@[self.seedLabel, self.seed], @[self.keyLabel, self.key]]];
    grid.rowSpacing = 8;
    grid.columnSpacing = 12;
    [grid columnAtIndex:0].xPlacement = NSGridCellPlacementTrailing;
    for (NSInteger r = 0; r < 2; r++) [grid rowAtIndex:r].yPlacement = NSGridCellPlacementCenter;
    grid.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:grid];

    // Encrypt and Decrypt.
    self.encrypt = [[FilledButton alloc] initWithTitle:@"Encrypt" tonal:NO target:self action:@selector(onEncrypt:)];
    self.decrypt = [[FilledButton alloc] initWithTitle:@"Decrypt" tonal:YES target:self action:@selector(onDecrypt:)];
    NSStackView *actions = [NSStackView stackViewWithViews:@[self.encrypt, self.decrypt]];
    actions.distribution = NSStackViewDistributionFillEqually;
    actions.spacing = 12;
    actions.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:actions];

    // A spinner and one line of news.
    self.spinner = [[NSProgressIndicator alloc] initWithFrame:NSZeroRect];
    self.spinner.style = NSProgressIndicatorStyleSpinning;
    self.spinner.controlSize = NSControlSizeSmall;
    self.spinner.displayedWhenStopped = NO;
    self.spinner.translatesAutoresizingMaskIntoConstraints = NO;
    self.status = [NSTextField wrappingLabelWithString:@" "];
    self.status.font = [NSFont systemFontOfSize:13];
    self.status.selectable = NO;
    self.status.accessibilityLabel = @"Status";
    self.status.translatesAutoresizingMaskIntoConstraints = NO;
    [self.status setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                          forOrientation:NSLayoutConstraintOrientationHorizontal];
    [page addSubview:self.spinner];
    [page addSubview:self.status];

    // Extra height goes to the text box, not to the line of news.
    NSLayoutConstraint *tall = [scroller.heightAnchor constraintEqualToConstant:4000];
    tall.priority = 200;    // as tall as the window allows, but never resizes the window
    tall.active = YES;
    for (NSView *v in @[self.status, grid, tools, actions])
        [v setContentHuggingPriority:NSLayoutPriorityDefaultHigh forOrientation:NSLayoutConstraintOrientationVertical];

    NSLayoutConstraint *snug = [self.status.heightAnchor constraintEqualToConstant:36];
    snug.priority = NSLayoutPriorityDefaultLow + 1;    // grows only for a long message
    snug.active = YES;

    const CGFloat m = 18;
    [NSLayoutConstraint activateConstraints:@[
        [scroller.topAnchor constraintEqualToAnchor:page.topAnchor constant:m],
        [scroller.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:m],
        [scroller.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-m],
        [scroller.heightAnchor constraintGreaterThanOrEqualToConstant:180],
        [self.placeholder.topAnchor constraintEqualToAnchor:scroller.topAnchor constant:11],
        [self.placeholder.leadingAnchor constraintEqualToAnchor:scroller.leadingAnchor constant:14],
        [tools.topAnchor constraintEqualToAnchor:scroller.bottomAnchor constant:8],
        [tools.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-m],
        [grid.topAnchor constraintEqualToAnchor:tools.bottomAnchor constant:12],
        [grid.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:m],
        [grid.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-m],
        [actions.topAnchor constraintEqualToAnchor:grid.bottomAnchor constant:16],
        [actions.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:m],
        [actions.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-m],
        [self.spinner.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:m],
        [self.spinner.topAnchor constraintEqualToAnchor:self.status.topAnchor],
        [self.status.topAnchor constraintEqualToAnchor:actions.bottomAnchor constant:14],
        [self.status.leadingAnchor constraintEqualToAnchor:self.spinner.trailingAnchor constant:8],
        [self.status.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-m],
        [self.status.heightAnchor constraintGreaterThanOrEqualToConstant:36],
        [self.status.bottomAnchor constraintEqualToAnchor:page.bottomAnchor constant:-m],
    ]];

    if (self.ready != BILGE_OK) {
        [self say:BAD text:@"Bilge's built-in character lists are broken. Please download Bilge again."];
        self.encrypt.enabled = NO;
        self.decrypt.enabled = NO;
    }
    [self.window makeFirstResponder:self.box];
}

- (void)applicationDidFinishLaunching:(NSNotification *)note {
    (void)note;
    self.copiedChange = -1;
    [self buildMenus];
    [self buildWindow];
    [self.window makeKeyAndOrderFront:nil];
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 140000
    if (@available(macOS 14.0, *)) [NSApp activate];
    else
#endif
        [NSApp activateIgnoringOtherApps:YES];
#ifdef BILGE_UI_TEST
    [self uiTest];
#endif
}

#ifdef BILGE_UI_TEST
// Only in test builds (build-mac.sh test): drives the window like a person
// would, prints what the box shows, and saves screenshots of the window.
// Used by the macOS job on GitHub to check that the Mac app gives the same
// encrypted text as the other systems.

- (void)shoot:(NSString *)name {
    NSView *v = self.window.contentView.superview;
    [v layoutSubtreeIfNeeded];
    [v displayIfNeeded];
    NSBitmapImageRep *rep = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
    [v cacheDisplayInRect:v.bounds toBitmapImageRep:rep];
    NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    NSString *dir = NSProcessInfo.processInfo.environment[@"BILGE_UI_TEST_DIR"] ?: @".";
    [png writeToFile:[dir stringByAppendingPathComponent:name] atomically:YES];
}

- (void)afterRun:(void (^)(void))next {
    if (self.busy) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 10), dispatch_get_main_queue(), ^{
            [self afterRun:next];
        });
    } else {
        next();
    }
}

- (void)uiTest {
    setvbuf(stdout, NULL, _IOLBF, 0);
    NSDictionary *env = NSProcessInfo.processInfo.environment;
    NSString *seed = env[@"BILGE_UI_TEST_SEED"], *key = env[@"BILGE_UI_TEST_KEY"];
    NSString *plain = env[@"BILGE_UI_TEST_TEXT"];
    if (env[@"BILGE_UI_TEST_DARK"]) NSApp.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    self.seed.text = seed;
    self.key.text = key;
    [self setBoxText:plain encrypted:NO];
    [self.encrypt performClick:nil];
    [self afterRun:^{
        NSString *encrypted = self.box.string;
        printf("ENCRYPTED %s\n", encrypted.UTF8String);
        printf("STATUS %s\n", self.status.stringValue.UTF8String);
        [self shoot:@"encrypted.png"];
        [self.decrypt performClick:nil];
        [self afterRun:^{
            printf("DECRYPTED %s\n", [self.box.string stringByReplacingOccurrencesOfString:@"\n"
                                                                                withString:@"\\n"].UTF8String);
            [self.seed toggle:nil];
            [self setBoxText:@"" encrypted:NO];
            [self say:NOTE text:@" "];
            [self shoot:@"empty.png"];
            // A bad key is pointed at.
            self.key.text = @"1..2";
            [self.encrypt performClick:nil];
            printf("BADKEY %s\n", self.status.stringValue.UTF8String);
            // Plain text gets the marks; encrypted text doesn't.
            [self putOnClipboard:@"plain" encrypted:NO];
            NSArray *types = NSPasteboard.generalPasteboard.types;
            printf("MARKS %d %d\n", [types containsObject:CONCEALED], [types containsObject:TRANSIENT]);
            [self clearCopied];
            printf("CLEARED %d\n", [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString] == nil);
            [self putOnClipboard:encrypted encrypted:YES];
            types = NSPasteboard.generalPasteboard.types;
            printf("UNMARKED %d\n", ![types containsObject:CONCEALED]);
            [NSPasteboard.generalPasteboard clearContents];
            fflush(stdout);
            [NSApp terminate:nil];
        }];
    }];
}
#endif

@end

int main(int argc, const char **argv) {
    (void)argc;
    (void)argv;
    @autoreleasepool {
        static Bilge *bilge;
        bilge = [[Bilge alloc] init];
        bilge.ready = bilge_init();
        NSApplication *app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyRegular;
        app.delegate = bilge;
        [app run];
    }
    return 0;
}
