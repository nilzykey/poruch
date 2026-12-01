package app.poruch

import android.Manifest
import android.app.Activity
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.InputType
import android.view.Gravity
import android.view.View
import android.view.inputmethod.InputMethodManager
import android.widget.*

class MainActivity : Activity() {
    private val bg = Color.parseColor("#14161B")
    private val card = Color.parseColor("#1E222A")
    private val amber = Color.parseColor("#FFB454")
    private val text = Color.parseColor("#F4F1EA")
    private val dim = Color.parseColor("#9AA0AB")
    private val green = Color.parseColor("#5CC98B")

    private lateinit var status: TextView
    private lateinit var who: TextView
    private lateinit var detail: TextView
    private lateinit var power: Button
    private lateinit var code: EditText
    private val ui = Handler(Looper.getMainLooper())
    private val p get() = VoiceService.prefs(this)

    private val perms = arrayOf(Manifest.permission.RECORD_AUDIO, Manifest.permission.BLUETOOTH_CONNECT,
        Manifest.permission.BLUETOOTH_ADVERTISE) +
        if (android.os.Build.VERSION.SDK_INT >= 33) arrayOf(Manifest.permission.POST_NOTIFICATIONS) else emptyArray()

    override fun onCreate(s: Bundle?) {
        super.onCreate(s)
        window.statusBarColor = bg; window.navigationBarColor = bg
        if (intent.hasExtra("testCode") && applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE != 0)
            p.edit().putString("code", intent.getStringExtra("testCode")).putBoolean("allowSpeaker", true).apply()

        val col = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(dp(20), dp(24), dp(20), dp(32)) }
        col.addView(label("Поруч", 30f, text).apply { typeface = android.graphics.Typeface.DEFAULT_BOLD })
        val top = box().apply { gravity = Gravity.CENTER_HORIZONTAL }
        status = label("Вимкнено", 20f, text).apply { gravity = Gravity.CENTER }
        who = label("", 15f, dim).apply { gravity = Gravity.CENTER; setPadding(0, dp(6), 0, dp(14)) }
        power = Button(this).apply {
            textSize = 18f; isAllCaps = false; setTextColor(bg); background = round(amber, 28)
            setOnClickListener { toggle() }
        }
        top.addView(status); top.addView(who); top.addView(power, LinearLayout.LayoutParams(-1, dp(56)))
        col.addView(top, gap())

        val c = box()
        c.addView(label("Спільне кодове слово", 15f, text))
        c.addView(label("Однакове на обох телефонах, від 6 символів. Розмова ним шифрується.", 13f, dim))
        code = EditText(this).apply {
            setText(p.getString("code", "")); setTextColor(this@MainActivity.text); textSize = 18f; isSingleLine = true
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD
            imeOptions = android.view.inputmethod.EditorInfo.IME_ACTION_DONE
            contentDescription = "Кодове слово"
        }
        c.addView(code)
        col.addView(c, gap())

        val o = box()
        o.addView(switch("Не передавати мій голос", "muted", false, null))
        o.addView(switch("Мікрофон навушників", "headset", false,
            "Вимкнено: мікрофон телефона, музика в повному стерео. Увімкнено: руки вільні й телефон може бути в кишені, але Bluetooth погіршує музику."))
        o.addView(switch("Приглушувати музику, коли говорять", "duck", true, null))
        o.addView(switch("Шумодав", "denoise", true, "Прибирає вулицю з голосу, який ви передаєте."))
        o.addView(switch("Прибирати мій голос із навушників", "own", true, "Коли стоїте поруч, ви не чуєте себе через мікрофон іншого телефона."))
        col.addView(o, gap())

        val sl = box()
        sl.addView(slider("Гучність голосу партнера", "vol", 50))
        sl.addView(slider("Чутливість мікрофона", "sens", 60))
        col.addView(sl, gap())

        detail = label("", 13f, dim)
        col.addView(box().apply { addView(detail) }, gap())

        setContentView(ScrollView(this).apply { setBackgroundColor(bg); isFillViewport = true; addView(col) })
        if (hasMic() && codeOk()) start()               // nothing to press: opening the app is enough
    }

    override fun onResume() { super.onResume(); ui.post(tick) }
    override fun onPause() { super.onPause(); ui.removeCallbacks(tick); saveCode() }

    private val tick = object : Runnable {
        override fun run() {
            val st = VoiceService.instance?.status()
            power.text = if (st == null) "Увімкнути" else "Вимкнути"
            status.text = st?.text ?: "Вимкнено"
            status.setTextColor(if (st?.linked == true) green else text)
            who.text = when { st == null -> ""; st.me && st.peer -> "говорите обоє"; st.me -> "вас чути"; st.peer -> "говорить партнер"; else -> "тиша" }
            detail.text = st?.detail ?: "Діагностика з'явиться після запуску."
            ui.postDelayed(this, 200)
        }
    }

    private fun toggle() {
        if (VoiceService.instance != null) { stopService(Intent(this, VoiceService::class.java)); return }
        saveCode()
        (getSystemService(INPUT_METHOD_SERVICE) as InputMethodManager).hideSoftInputFromWindow(code.windowToken, 0)
        if (!codeOk()) { Toast.makeText(this, "Введіть кодове слово, від 6 символів", Toast.LENGTH_LONG).show(); code.requestFocus(); return }
        if (perms.any { checkSelfPermission(it) != PackageManager.PERMISSION_GRANTED }) requestPermissions(perms, 1) else start()
    }

    override fun onRequestPermissionsResult(r: Int, n: Array<String>, g: IntArray) {
        if (hasMic()) start() else Toast.makeText(this, "Без доступу до мікрофона та Bluetooth застосунок не працює", Toast.LENGTH_LONG).show()
    }

    private fun start() { startForegroundService(Intent(this, VoiceService::class.java)) }
    private fun hasMic() = perms.take(3).all { checkSelfPermission(it) == PackageManager.PERMISSION_GRANTED }
    private fun codeOk() = (p.getString("code", "") ?: "").trim().length >= 6

    private fun saveCode() {
        val v = code.text.toString().trim()
        if (v == p.getString("code", "")) return
        p.edit().putString("code", v).apply()
        if (VoiceService.instance != null) {            // new key: restart the engine
            stopService(Intent(this, VoiceService::class.java))
            if (codeOk() && hasMic()) ui.postDelayed({ if (!isFinishing) start() }, 600)
        }
    }

    // ---------------------------------------------------------------- small view helpers
    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()
    private fun round(c: Int, r: Int) = GradientDrawable().apply { setColor(c); cornerRadius = dp(r).toFloat() }
    private fun gap() = LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(14) }
    private fun label(s: String, size: Float, c: Int) = TextView(this).apply { text = s; textSize = size; setTextColor(c) }
    private fun box() = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL; background = round(card, 18); setPadding(dp(16), dp(14), dp(16), dp(14))
    }
    private fun switch(title: String, key: String, def: Boolean, hint: String?): View = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        addView(Switch(this@MainActivity).apply {
            text = title; textSize = 16f; setTextColor(this@MainActivity.text); isChecked = p.getBoolean(key, def); minHeight = dp(48)
            setOnCheckedChangeListener { _, v -> p.edit().putBoolean(key, v).apply() }
        }, LinearLayout.LayoutParams(-1, -2))
        if (hint != null) addView(label(hint, 13f, dim).apply { setPadding(0, 0, dp(56), dp(8)) })
    }
    private fun slider(title: String, key: String, def: Int): View = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        addView(label(title, 16f, this@MainActivity.text))
        addView(SeekBar(this@MainActivity).apply {
            max = 100; progress = p.getInt(key, def); minimumHeight = dp(48); contentDescription = title
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(s: SeekBar, v: Int, u: Boolean) { if (u) p.edit().putInt(key, v).apply() }
                override fun onStartTrackingTouch(s: SeekBar) {}
                override fun onStopTrackingTouch(s: SeekBar) {}
            })
        })
    }
}
