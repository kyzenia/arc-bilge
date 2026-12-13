package io.github.kyzenia.bilge

import android.content.ClipData
import android.content.ClipDescription
import android.content.ClipboardManager
import android.os.Build
import android.os.Bundle
import android.os.PersistableBundle
import android.view.View
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.widget.Button
import android.widget.EditText
import androidx.activity.enableEdgeToEdge
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import androidx.core.widget.doAfterTextChanged
import com.google.android.material.progressindicator.LinearProgressIndicator
import com.google.android.material.snackbar.Snackbar
import com.google.android.material.textfield.TextInputLayout

class MainActivity : AppCompatActivity() {

    private lateinit var text: EditText
    private lateinit var seed: EditText
    private lateinit var key: EditText
    private lateinit var seedLayout: TextInputLayout
    private lateinit var keyLayout: TextInputLayout
    private lateinit var progress: LinearProgressIndicator
    private lateinit var coordinator: View
    private lateinit var actions: View
    private lateinit var buttons: List<Button>

    private var busy = false
    private var snackbar: Snackbar? = null
    // True while the text box holds encrypted text that Bilge just wrote, so
    // copying it doesn't need to be hidden from the clipboard preview.
    private var holdsEncrypted = false
    private var settingText = false

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)
        // Keeps the text out of screenshots and the recent apps screen.
        window.setFlags(WindowManager.LayoutParams.FLAG_SECURE, WindowManager.LayoutParams.FLAG_SECURE)
        setContentView(R.layout.activity_main)

        coordinator = findViewById(R.id.coordinator)
        actions = findViewById(R.id.actions)
        text = findViewById(R.id.text)
        seed = findViewById(R.id.seed)
        key = findViewById(R.id.key)
        seedLayout = findViewById(R.id.seedLayout)
        keyLayout = findViewById(R.id.keyLayout)
        progress = findViewById(R.id.progress)
        val paste = findViewById<Button>(R.id.paste)
        val copy = findViewById<Button>(R.id.copy)
        val clear = findViewById<Button>(R.id.clear)
        val encrypt = findViewById<Button>(R.id.encrypt)
        val decrypt = findViewById<Button>(R.id.decrypt)
        buttons = listOf(paste, copy, clear, encrypt, decrypt)

        // Edge to edge: keep the content clear of the status bar, the
        // navigation bar and the keyboard.
        ViewCompat.setOnApplyWindowInsetsListener(findViewById(R.id.root)) { v, insets ->
            val bars = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
            val ime = insets.getInsets(WindowInsetsCompat.Type.ime())
            v.updatePadding(bars.left, bars.top, bars.right, maxOf(bars.bottom, ime.bottom))
            WindowInsetsCompat.CONSUMED
        }

        paste.setOnClickListener { pasteText() }
        copy.setOnClickListener { copyText() }
        clear.setOnClickListener { setBoxText("") }
        encrypt.setOnClickListener { crypt(decrypt = false) }
        decrypt.setOnClickListener { crypt(decrypt = true) }

        text.doAfterTextChanged { if (!settingText) holdsEncrypted = false }
        seed.doAfterTextChanged { seedLayout.error = null }
        key.doAfterTextChanged { keyLayout.error = null }
    }

    private fun setBoxText(value: String, encrypted: Boolean = false) {
        settingText = true
        text.setText(value)
        settingText = false
        holdsEncrypted = encrypted
    }

    private fun message(msg: String, long: Boolean = false, copyAction: Boolean = false) {
        snackbar?.dismiss()
        val bar = Snackbar.make(coordinator, msg, if (long) Snackbar.LENGTH_LONG else Snackbar.LENGTH_SHORT)
        bar.anchorView = actions
        bar.setTextMaxLines(5)
        if (copyAction) bar.setAction(R.string.copy) { copyText() }
        bar.show()
        snackbar = bar
    }

    private fun pasteText() {
        val clipboard = getSystemService(ClipboardManager::class.java)
        val item = clipboard.primaryClip?.takeIf { it.itemCount > 0 }?.getItemAt(0)
        val pasted = item?.coerceToText(this)?.toString()
        if (pasted.isNullOrEmpty()) {
            message(getString(R.string.nothing_to_paste))
            return
        }
        setBoxText(pasted)
    }

    private fun copyText() {
        val value = text.text.toString()
        if (value.isEmpty()) {
            message(getString(R.string.nothing_to_copy))
            return
        }
        val clip = ClipData.newPlainText(getString(R.string.app_name), value)
        if (!holdsEncrypted && Build.VERSION.SDK_INT >= 33) {
            // Plain text: Android hides it in the "copied" preview.
            clip.description.extras = PersistableBundle().apply {
                putBoolean(ClipDescription.EXTRA_IS_SENSITIVE, true)
            }
        }
        getSystemService(ClipboardManager::class.java).setPrimaryClip(clip)
        if (Build.VERSION.SDK_INT < 33) message(getString(R.string.copied))   // newer Android shows its own
    }

    /**
     * The typed seed or key as ASCII bytes. Anything that can't be part of
     * one (letters from other scripts, control characters) becomes "?",
     * which Bilge refuses.
     */
    private fun asciiOf(field: EditText): ByteArray {
        val s = field.text ?: ""
        return ByteArray(s.length) { i ->
            val c = s[i]
            val ok = c.code in 32..126 || c == '\t' || c == '\n' || c == '\r'
            (if (ok) c.code else '?'.code).toByte()
        }
    }

    private fun setBusy(on: Boolean) {
        busy = on
        buttons.forEach { it.isEnabled = !on }
        text.isEnabled = !on
        seed.isEnabled = !on
        key.isEnabled = !on
        progress.visibility = if (on) View.VISIBLE else View.INVISIBLE
    }

    private fun crypt(decrypt: Boolean) {
        if (busy) return
        snackbar?.dismiss()
        currentFocus?.let { focused ->
            getSystemService(InputMethodManager::class.java).hideSoftInputFromWindow(focused.windowToken, 0)
        }
        val input = text.text.toString().toByteArray(Charsets.UTF_8)
        val seedBytes = asciiOf(seed)
        val keyBytes = asciiOf(key)
        setBusy(true)

        Thread {
            val info = LongArray(5)
            var failure: Throwable? = null
            val out = try {
                BilgeNative.crypt(input, seedBytes, keyBytes, decrypt, info)
            } catch (e: Throwable) {
                failure = e
                null
            }
            input.fill(0)
            seedBytes.fill(0)
            keyBytes.fill(0)
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                setBusy(false)
                if (failure != null) {
                    message(getString(R.string.error_internal, failure.toString()), long = true)
                } else {
                    show(decrypt, info, out)
                }
                out?.fill(0)
            }
        }.start()
    }

    private fun show(decrypt: Boolean, info: LongArray, out: ByteArray?) {
        val code = info[0].toInt()
        val bad = "U+%04X".format(info[1])
        val line = info[2]
        val column = info[3]
        when (code) {
            BilgeNative.OK -> {
                setBoxText(String(out ?: ByteArray(0), Charsets.UTF_8), encrypted = !decrypt)
                message(getString(if (decrypt) R.string.done_decrypt else R.string.done_encrypt), copyAction = true)
            }
            BilgeNative.BAD_SEED -> seedLayout.error = getString(R.string.error_seed)
            BilgeNative.BAD_KEY -> keyLayout.error = getString(R.string.error_key)
            BilgeNative.BAD_UTF8 -> message(
                getString(R.string.error_utf8, getString(if (decrypt) R.string.verb_decrypt else R.string.verb_encrypt)),
                long = true,
            )
            BilgeNative.BAD_CHAR -> {
                selectCharacter(info[4])
                message(getString(R.string.error_char, bad, line, column), long = true)
            }
            BilgeNative.NOT_PACKED -> {
                selectCharacter(info[4])
                message(getString(R.string.error_not_packed, bad, line, column), long = true)
            }
            BilgeNative.DAMAGED -> {
                selectCharacter(info[4])
                message(getString(R.string.error_damaged, line, column), long = true)
            }
            BilgeNative.NO_MEMORY, BilgeNative.KDF_FAILED -> message(getString(R.string.error_memory), long = true)
            else -> message(getString(R.string.error_internal, "code $code"), long = true)
        }
    }

    /** Selects the character the engine stopped at, so it's easy to find. */
    private fun selectCharacter(offset: Long) {
        val s = text.text.toString()
        val count = s.codePointCount(0, s.length)
        if (offset < 0 || offset >= count) return
        val start = s.offsetByCodePoints(0, offset.toInt())
        val end = s.offsetByCodePoints(start, 1)
        text.requestFocus()
        text.setSelection(start, end)
    }
}
