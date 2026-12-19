package com.zona.bo1vk;

import android.animation.ObjectAnimator;
import android.animation.ValueAnimator;
import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffColorFilter;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.RenderEffect;
import android.graphics.Shader;
import android.graphics.SurfaceTexture;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.media.MediaPlayer;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.text.InputType;
import android.util.Log;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.PixelCopy;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.TextureView;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.webkit.JavascriptInterface;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.widget.Button;
import android.widget.EditText;
import android.widget.ProgressBar;
import android.widget.SeekBar;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Locale;

public class MainActivity extends Activity implements SurfaceHolder.Callback {
    private static final String TAG = "BO1-JAVA";
    private static final String BO1_DATA_ROOT = "/storage/emulated/0/BO1/data";

    static {
        System.loadLibrary("bo1_android_vk");
    }

    // JNI directo al motor nativo REAL de BO1 (Fase 1: database/ + universal/ + xanim/ + cm_trace + bg_pmove)
    private native void nativeGraphics(int[] options);
    private GraphicsSettings graphicsSettings;

    private native void nativeOnSurfaceCreated(Surface surface);
    private native void nativeOnSurfaceChanged(int width, int height);
    private native void nativeOnSurfaceDestroyed();
    private native String nativeGetGpuInfo();
    private native String nativeLoadMap(String ffPath, String zoneName, String mapSlug, String dataRoot);
    private native void nativeSetMoveInput(float forward, float right, float up);
    private native void nativeAddLookDelta(float dYawDeg, float dPitchDeg);
    private native void nativeSetButton(int btnId, boolean pressed); // 0=jump,1=sprint,2=crouch,3=prone,4=fire,5=use,6=reload,7=melee,8=ads,9=frag
    private native void nativeSwapWeapon();
    private native boolean nativeRestartLevel();
    private native void nativeAddTestPoints(int delta);
    private native void nativeSetPaused(boolean paused);
    private native void nativeSetAudioMuted(boolean muted);
    private native boolean nativeToggleNoclip();
    private native boolean nativeToggleThirdPerson();
    private native void nativeResetCamera();
    private native String nativeGetHudStats();
    private native String nativeGetCursorHint();
    private native int[] nativeGetBo1UiTexture(String imageName);
    private native String nativeGetBo1FontJson(String preferredName);
    private native String nativeGetBo1Localize(String ref, String fallback);

    private SurfaceView surfaceView;
    private View brightnessFilter;
    private int brightness;
    private WebView menuWebView;
    private FrameLayout hudOverlay;
    private FrameLayout pauseOverlay;
    private FrameLayout gameOverOverlay;
    private FrameLayout loadingOverlay;
    private ImageView loadingBgArtView;
    private TextureView loadingVideoView;
    private TextView loadingMapTitleText;
    private TextView loadingStatusText;
    private MediaPlayer loadingMediaPlayer;
    private Surface loadingVideoSurface;
    private ObjectAnimator loadingPulseAnim;
    private String pendingLoadingVideoPath;
    private boolean loadingScreenVisible = false;
    private boolean loadingReadyToContinue = false;
    private int loadingDotTick = 0;
    private ImageView lowHealthOverlayView;
    private View damageFlashView;
    private DamageDirOverlayView damageDirView;
    private ServerHudOverlayView serverHudView;
    private ImageView pauseBlurBgView;
    private Bitmap pauseBlurBitmap;
    private Button pauseResumeBtn;
    private Button pauseRestartBtn;
    private Button pauseExitBtn;
    private TextView hudStatsText;
    private TextView pauseTitleText;
    private Button useBtn;
    private Button pauseAudioBtn;
    private Button pauseTpBtn;
    private Button pauseSensBtn;
    private Button pauseHudAlphaBtn;
    private Button pauseModeBtn;
    private Button sprintBtn;
    private Button crouchBtn;
    private ImageView stick;
    private final DualTouch grenadeTouch = new DualTouch(true);
    private final DualTouch stanceTouch = new DualTouch(false);
    private final Runnable releaseFrag = () -> nativeSetButton(9, false);
    private HudLayout controls;
    private boolean autoSprint, aimFire, stickSprint, manualSprint, padSprint;
    private boolean adsToggle, fireDown, fireAim, touchFire;
    private Button adsBtn;
    private final Runnable aimAndFire = () -> {
        if (!fireDown || this.isPaused || !this.inGame) return;
        fireAim = true;
        syncWeapons();
    };
    private final Runnable endShot = () -> {
        touchFire = false;
        syncWeapons();
    };

    private boolean isNoclip = false;
    private boolean isThirdPerson = false;
    private boolean isPaused = false;
    private boolean isAudioMuted = false;
    private boolean crouchToggle = false;
    private boolean proneToggle = false;
    private boolean scoreboardToggle = false;
    private float gamepadLookX = 0f;
    private float gamepadLookY = 0f;
    private boolean gamepadFireHeld = false;
    private boolean gamepadAdsHeld = false;
    private float lookSensitivity = 0.25f;
    private int sensLevel = 1; // 0=BAJA, 1=MEDIA, 2=ALTA
    private int hudOpacityLevel = 0; // 0=100%, 1=75%, 2=50%

    private String currentZone = "zombie_theater";
    private String currentSlug = "kino";
    private String currentTitle = "Kino der Toten";

    // Dropbox resumable per-map downloader integrated into loadingOverlay (60% centered white line)
    private DropboxDataDownloader dataDownloader;
    private LinearLayout loadingDlPanel;
    private View loadingDlLineFill;
    private TextView loadingDlDetailText;
    private Button loadingCancelBtn;
    private volatile boolean loadingDownloading = false;

    // Runtime Dropbox credential modal (no App Key compiled into the APK; values persist in prefs)
    private static final String CRED_PREF_APP_KEY       = "dropbox_app_key";
    private static final String CRED_PREF_APP_SECRET    = "dropbox_app_secret";
    private static final String CRED_PREF_REFRESH_TOKEN = "dropbox_refresh_token";
    private static final String CRED_PREF_MODE          = "dropbox_cred_mode"; // "dev" | "user"
    private FrameLayout loadingCredModal;
    private TextView loadingCredInfoText;
    private TextView loadingCredDevNotice;
    private TextView loadingCredErrorText;
    private LinearLayout loadingCredSecretRow;
    private LinearLayout loadingCredTokenRow;
    private EditText loadingCredAppKeyEdit;
    private EditText loadingCredSecretEdit;
    private EditText loadingCredTokenEdit;
    private Button loadingCredAcceptBtn;
    private Button loadingCredDevBtn;
    private boolean loadingCredDevMode = false;
    private final Object loadingCredLock = new Object();
    private boolean loadingCredWaiting = false;
    private boolean loadingCredResultReady = false;
    private boolean loadingCredCancelled = false;
    private CredentialPromptResult loadingCredResult = null;

    private static final class CredentialPromptResult {
        final DropboxDataDownloader.Credentials credentials;
        final boolean devMode;
        final boolean emptyAccept;
        final boolean cancelled;

        CredentialPromptResult(DropboxDataDownloader.Credentials credentials, boolean devMode,
                               boolean emptyAccept, boolean cancelled) {
            this.credentials = credentials;
            this.devMode = devMode;
            this.emptyAccept = emptyAccept;
            this.cancelled = cancelled;
        }

        static CredentialPromptResult cancelled() {
            return new CredentialPromptResult(null, false, false, true);
        }
    }

    private final Handler uiHandler = new Handler(Looper.getMainLooper());
    private boolean inGame = false;
    private boolean permissionRequested = false;
    private final java.util.concurrent.atomic.AtomicBoolean loadingMap = new java.util.concurrent.atomic.AtomicBoolean(false);

    // Controles táctiles dual-thumb (izquierda = mover, derecha = mirar)
    private int movePointerId = -1;
    private float moveStartX = 0f, moveStartY = 0f;
    private int lookPointerId = -1;
    private float lookLastX = 0f, lookLastY = 0f;
    private float moveForward = 0f, moveRight = 0f, moveUp = 0f;

    private final Runnable hudTicker = new Runnable() {
        @Override
        public void run() {
            if (inGame && hudOverlay != null) {
                updateHudFromNative();
            }
            uiHandler.postDelayed(this, 80);
        }
    };

    // 60 Hz right-stick look ticker for Bluetooth/USB gamepads
    private final Runnable gamepadLookTicker = new Runnable() {
        @Override
        public void run() {
            if (inGame && !isPaused && (Math.abs(gamepadLookX) > 0.01f || Math.abs(gamepadLookY) > 0.01f)) {
                final float speed = 3.2f * (lookSensitivity / 0.25f);
                nativeAddLookDelta(-gamepadLookX * speed, gamepadLookY * speed);
            }
            uiHandler.postDelayed(this, 16);
        }
    };

    private void updateHudFromNative() {
        final String raw = nativeGetHudStats();
        if (raw == null || raw.isEmpty()) return;
        try {
            JSONObject j = new JSONObject(raw);
            final int sv    = j.optInt("sv", 0);
            final int hp    = j.optInt("hp", 100);
            final int kills = j.optInt("k", 0);
            final int zmb   = j.optInt("z", 0);
            final int fps   = j.optInt("fps", 0);
            final float lh  = (float) j.optDouble("lh", 0.0);
            final float df  = (float) j.optDouble("df", 0.0);
            final JSONArray dd = j.optJSONArray("dd");
            final JSONArray he = j.optJSONArray("he");
            final int over  = j.optInt("over", 0);
            final String hint = j.optString("hint", "");

            if (hudStatsText != null) {
                hudStatsText.setText(fps + " FPS · Z:" + zmb + " · K:" + kills + " · HP:" + hp);
            }

            // Layer 1: Brief red hit flash on ps.damageEvent (CG_DamageFeedback)
            if (damageFlashView != null) {
                if (sv == 1 && df > 0.01f && !isPaused) {
                    damageFlashView.setBackgroundColor(Color.argb((int) (Math.min(1f, df) * 255f), 175, 10, 10));
                    damageFlashView.setVisibility(View.VISIBLE);
                } else {
                    damageFlashView.setVisibility(View.GONE);
                }
            }

            // Layer 2: Directional blood arc (images/hit_direction.iwi + CG_DrawDamageDirectionIndicators)
            if (damageDirView != null) {
                damageDirView.updateSlots((sv == 1 && !isPaused) ? dd : null);
            }

            // Server-driven 2D HudElems (ps.hud.archival/current: perk icons, powerups, GSC alerts)
            if (serverHudView != null) {
                serverHudView.updateElems((sv == 1 && !isPaused) ? he : null);
            }

            // Layer 3: Authentic BO1 overlay_low_health.iwi driven by CG_PulseLowHealthOverlay / CG_FadeLowHealthOverlay
            if (lowHealthOverlayView != null) {
                if (sv == 1 && lh > 0.01f && !isPaused) {
                    lowHealthOverlayView.setAlpha(Math.max(0f, Math.min(1f, lh)));
                    lowHealthOverlayView.setVisibility(View.VISIBLE);
                } else {
                    lowHealthOverlayView.setVisibility(View.GONE);
                }
            }

            if (useBtn != null) {
                boolean hasHint = (hint != null && !hint.isEmpty() && !isPaused);
                useBtn.setSelected(hasHint);
            }

            // Authentic BO1 GSC draws "GAME OVER / You Survived X Rounds" via ServerHudOverlayView;
            // we only show minimal touch Restart/Quit controls at the bottom when dead.
            if (gameOverOverlay != null) {
                gameOverOverlay.setVisibility((over == 1 && !isPaused) ? View.VISIBLE : View.GONE);
            }
        } catch (Exception ignored) {
        }
    }

    private static final String[][] MAP_CATALOG = {
        {"zombie_theater",        "kino",      "Kino der Toten"},
        {"zombie_pentagon",       "five",      "Five"},
        {"zombie_cod5_factory",   "riese",     "Der Riese"},
        {"zombie_cod5_prototype", "nacht",     "Nacht der Untoten"},
        {"zombie_cod5_asylum",    "verruckt",  "Verrückt"},
        {"zombie_cod5_sumpf",     "shinonuma", "Shi No Numa"},
        {"zombie_cosmodrome",     "ascension", "Ascension"},
        {"zombie_coast",          "cotd",      "Call of the Dead"},
        {"zombie_temple",         "shangrila", "Shangri-La"},
        {"zombie_moon",           "moon",      "Moon"}
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        graphicsSettings = new GraphicsSettings(this, this::nativeGraphics);
        graphicsSettings.restore();
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        hideSystemUi();
        ensureAllFilesAccess();
        loadPersistentSettings();

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);

        surfaceView = new SurfaceView(this);
        surfaceView.getHolder().addCallback(this);
        surfaceView.setOnTouchListener((v, ev) -> handleGameTouch(ev));
        root.addView(surfaceView, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        hudOverlay = buildInGameHud();
        hudOverlay.setVisibility(View.GONE);
        root.addView(hudOverlay, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        menuWebView = new WebView(this);
        menuWebView.setBackgroundColor(Color.BLACK);
        WebSettings ws = menuWebView.getSettings();
        ws.setJavaScriptEnabled(true);
        ws.setAllowFileAccess(true);
        ws.setAllowFileAccessFromFileURLs(true);
        ws.setAllowUniversalAccessFromFileURLs(true);
        ws.setDomStorageEnabled(true);
        menuWebView.addJavascriptInterface(new Bo1Bridge(), "Bo1Bridge");
        menuWebView.loadUrl("file:///android_asset/menu/index.html");
        root.addView(menuWebView, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        loadingOverlay = buildLoadingScreenOverlay();
        loadingOverlay.setVisibility(View.GONE);
        root.addView(loadingOverlay, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        setContentView(root);
        uiHandler.postDelayed(hudTicker, 250);
        uiHandler.postDelayed(gamepadLookTicker, 16);

        String autoMap = getIntent() != null ? getIntent().getStringExtra("auto_map") : null;
        if (autoMap != null && !autoMap.isEmpty()) {
            final String targetZone = autoMap;
            uiHandler.postDelayed(() -> {
                for (String[] entry : MAP_CATALOG) {
                    if (entry[0].equals(targetZone) || entry[1].equals(targetZone)) {
                        new Bo1Bridge().launchMap(entry[0], entry[1], entry[2]);
                        break;
                    }
                }
            }, 600);
        }
    }

    private FrameLayout buildInGameHud() {
        FrameLayout hud = new FrameLayout(this);
        // Composite only over the game surface, below every Android HUD element.
        brightnessFilter = new View(this);
        hud.addView(brightnessFilter, new FrameLayout.LayoutParams(-1, -1));
        applyBrightness();
        stick = new ImageView(this);
        stick.setImageDrawable(hudImage("joystick-palanca"));
        stick.setVisibility(View.INVISIBLE);
        int diameter = Math.round(56 * getResources().getDisplayMetrics().density);
        hud.addView(stick, new FrameLayout.LayoutParams(diameter, diameter));

        // Capa 3 de daño BO1: images/overlay_low_health.iwi (CG_PulseLowHealthOverlay / CG_FadeLowHealthOverlay)
        lowHealthOverlayView = new ImageView(this);
        lowHealthOverlayView.setScaleType(ImageView.ScaleType.FIT_XY);
        lowHealthOverlayView.setVisibility(View.GONE);
        lowHealthOverlayView.setClickable(false);
        lowHealthOverlayView.setFocusable(false);
        hud.addView(lowHealthOverlayView, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        // Capa 1 de daño BO1: destello rojo breve al recibir golpe (CG_DamageFeedback)
        damageFlashView = new View(this);
        damageFlashView.setVisibility(View.GONE);
        damageFlashView.setClickable(false);
        damageFlashView.setFocusable(false);
        hud.addView(damageFlashView, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        // Capa 2 de daño BO1: sangre direccional rotada (images/hit_direction.iwi, CG_DrawDamageDirectionIndicators)
        damageDirView = new DamageDirOverlayView(this);
        damageDirView.setClickable(false);
        damageDirView.setFocusable(false);
        hud.addView(damageDirView, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        // Elementos 2D reales del servidor (ps.hud.archival/current: iconos de perks, powerups, textos GSC)
        serverHudView = new ServerHudOverlayView(this);
        serverHudView.setClickable(false);
        serverHudView.setFocusable(false);
        hud.addView(serverHudView, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        controls = new HudLayout(this);
        hud.addView(controls, new FrameLayout.LayoutParams(-1,-1));

        Button pauseBtn = hudIcon("pausa", "Pausa");
        pauseBtn.setOnClickListener(v -> setPaused(true));
        controls.addControl(pauseBtn, "pausa", 0, 0);

        Button scoreBtn = hudIcon("score", "SCORE");
        scoreBtn.setOnClickListener(v -> {
            scoreboardToggle = !scoreboardToggle;
            nativeSetButton(11, scoreboardToggle);
            scoreBtn.setSelected(scoreboardToggle);
        });
        controls.addControl(scoreBtn, "score", 1, 0);

        // 2. Telemetría discreta arriba derecha (FPS / Zombies / Bajas / HP)
        hudStatsText = new TextView(this);
        hudStatsText.setTextColor(0xCCE8EEF5);
        hudStatsText.setTextSize(11f);
        hudStatsText.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        hudStatsText.setBackgroundColor(0x88000000);
        hudStatsText.setPadding(12, 6, 12, 6);
        hudStatsText.setText("BO1 ZOMBIES");
        FrameLayout.LayoutParams lpStats = new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.END);
        lpStats.topMargin = 14;
        lpStats.rightMargin = 18;
        hud.addView(hudStatsText, lpStats);

        // 4. Controles de combate táctiles abajo derecha (arma/munición/granadas/mira/prompts vienen del motor BO1)
        Button swapBtn = hudIcon("switch-weapon", "Cambiar arma");
        swapBtn.setOnClickListener(v -> nativeSwapWeapon());
        controls.addControl(swapBtn, "switch-weapon", 3, 3);

        Button fragBtn = hudIcon("granada", "Granada / mantener para táctica");
        fragBtn.setOnTouchListener(grenadeTouch);
        controls.addControl(fragBtn, "granada", 2, 3);

        Button meleeBtn = hudIcon("cuchillo", "MELEE");
        meleeBtn.setOnTouchListener((v, ev) -> {
            int act = ev.getActionMasked();
            if (act == MotionEvent.ACTION_DOWN) nativeSetButton(7, true);
            else if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL) nativeSetButton(7, false);
            return true;
        });
        controls.addControl(meleeBtn, "cuchillo", 1, 3);

        adsBtn = hudIcon("apuntar", "ADS");
        adsBtn.setOnClickListener(v -> {
            adsToggle = !adsToggle;
            syncWeapons();
        });
        enableLookDrag(adsBtn, (v, ev) -> {
            if (ev.getActionMasked() == MotionEvent.ACTION_DOWN) v.performClick();
            return true;
        });
        controls.addControl(adsBtn, "apuntar", 0, 3);
        useBtn = hudIcon("usar", "USE");
        useBtn.setOnTouchListener((v, ev) -> {
            int act = ev.getActionMasked();
            if (act == MotionEvent.ACTION_DOWN) nativeSetButton(5, true);
            else if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL) nativeSetButton(5, false);
            return true;
        });
        controls.addControl(useBtn, "usar", 2, 2);

        Button reloadBtn = hudIcon("recargar", "RELOAD");
        reloadBtn.setOnTouchListener((v, ev) -> {
            int act = ev.getActionMasked();
            if (act == MotionEvent.ACTION_DOWN) nativeSetButton(6, true);
            else if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL) nativeSetButton(6, false);
            return true;
        });
        controls.addControl(reloadBtn, "recargar", 1, 2);

        Button fireBtn = hudIcon("disparar", "FIRE");
        enableLookDrag(fireBtn, this::handleFire);
        controls.addControl(fireBtn, "disparar", 0, 2);
        sprintBtn = hudIcon("correr", "SPRINT");
        enableLookDrag(sprintBtn, (v, ev) -> {
            int act = ev.getActionMasked();
            if (act == MotionEvent.ACTION_DOWN) manualSprint = true;
            else if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL) manualSprint = false;
            syncSprint();
            return true;
        });
        controls.addControl(sprintBtn, "correr", 1, 1);

        Button jumpBtn = hudIcon("saltar", "JUMP");
        jumpBtn.setOnTouchListener((v, ev) -> {
            int act = ev.getActionMasked();
            if (act == MotionEvent.ACTION_DOWN) {
                if (crouchToggle || proneToggle) {
                    crouchToggle = proneToggle = false;
                    nativeSetButton(2, false);
                    nativeSetButton(3, false);
                    updateStanceButtonsUi();
                }
                nativeSetButton(0, true);
            } else if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL) {
                nativeSetButton(0, false);
            }
            return true;
        });
        controls.addControl(jumpBtn, "saltar", 0, 1);
        crouchBtn = hudIcon("agacharse", "Agacharse / mantener para tumbarse");
        crouchBtn.setOnTouchListener(stanceTouch);
        controls.addControl(crouchBtn, "agacharse", 0, 0);
        Button upBtn = makeHudButton("▲ UP", 0xCC1B4F9C);
        upBtn.setOnTouchListener((v, ev) -> {
            int act = ev.getActionMasked();
            if (act == MotionEvent.ACTION_DOWN) { moveUp = 1f; pushMove(); }
            else if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL) { moveUp = 0f; pushMove(); }
            return true;
        });
        controls.addControl(upBtn, "up", 0, 1);

        Button downBtn = makeHudButton("▼ DOWN", 0xCC1B4F9C);
        downBtn.setOnTouchListener((v, ev) -> {
            int act = ev.getActionMasked();
            if (act == MotionEvent.ACTION_DOWN) { moveUp = -1f; pushMove(); }
            else if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL) { moveUp = 0f; pushMove(); }
            return true;
        });
        controls.addControl(downBtn, "down", 0, 0);
        applyHudOpacity();

        pauseOverlay = buildPauseOverlay();
        pauseOverlay.setVisibility(View.GONE);
        hud.addView(pauseOverlay, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        // Pantalla de Game Over
        gameOverOverlay = buildGameOverOverlay();
        gameOverOverlay.setVisibility(View.GONE);
        hud.addView(gameOverOverlay, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        return hud;
    }

    private void applyBrightness() {
        // A light veil lifts shadows. A darker veil can attenuate more without clipping.
        brightnessFilter.setVisibility(brightness == 0 ? View.GONE : View.VISIBLE);
        brightnessFilter.setBackgroundColor(brightness > 0 ? Color.WHITE : Color.BLACK);
        brightnessFilter.setAlpha(Math.abs(brightness) * (brightness > 0 ? 0.003f : 0.006f));
    }

    private String brightnessLabel() {
        return "BRILLO: " + (brightness > 0 ? "+" : "") + brightness;
    }

    private void showBrightness(Button setting, Runnable restore) {
        android.app.Dialog preview = new android.app.Dialog(this,
            android.R.style.Theme_Material_NoActionBar_Fullscreen);
        android.view.Window window = preview.getWindow();
        window.setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(Color.TRANSPARENT));
        window.clearFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND);
        window.getDecorView().setSystemUiVisibility(getWindow().getDecorView().getSystemUiVisibility());
        LinearLayout bar = new LinearLayout(this);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setBackgroundColor(0xee171d25);
        bar.setPadding(32, 12, 32, 12);
        TextView value = new TextView(this);
        value.setTextColor(Color.WHITE);
        value.setText(brightnessLabel());
        value.setEms(8);
        bar.addView(value);
        SeekBar slider = new SeekBar(this);
        slider.setContentDescription("Brillo");
        slider.setMax(200);
        slider.setProgress(brightness + 100);
        slider.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            public void onProgressChanged(SeekBar seek, int progress, boolean user) {
                brightness = progress - 100;
                value.setText(brightnessLabel());
                applyBrightness();
            }
            public void onStartTrackingTouch(SeekBar seek) {}
            public void onStopTrackingTouch(SeekBar seek) {}
        });
        bar.addView(slider, new LinearLayout.LayoutParams(0, -2, 1));
        Button reset = makePauseMenuButton("ORIGINAL", 0xff303943);
        reset.setOnClickListener(v -> slider.setProgress(100));
        bar.addView(reset);
        Button done = makePauseMenuButton("LISTO", 0xffa8332a);
        done.setOnClickListener(v -> preview.dismiss());
        bar.addView(done);
        FrameLayout panel = new FrameLayout(this);
        panel.addView(bar, new FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM));
        preview.setContentView(panel);
        preview.setOnDismissListener(d -> {
            savePersistentSettings();
            setting.setText(brightnessLabel());
            pauseOverlay.setVisibility(View.VISIBLE);
            if (!isFinishing() && !isDestroyed()) restore.run();
        });
        pauseOverlay.setVisibility(View.GONE);
        preview.show();
        window.setLayout(-1, -1);
    }

    private FrameLayout buildPauseOverlay() {
        // Menú de pausa simple estilo BO1 Zombies: fondo del juego difuminado (blur) + PAUSED arriba + opciones abajo
        FrameLayout ov = new FrameLayout(this);
        ov.setBackgroundColor(0x99000000);
        ov.setClickable(true);

        pauseBlurBgView = new ImageView(this);
        pauseBlurBgView.setScaleType(ImageView.ScaleType.FIT_XY);
        pauseBlurBgView.setClickable(false);
        if (Build.VERSION.SDK_INT >= 31) {
            pauseBlurBgView.setRenderEffect(
                RenderEffect.createBlurEffect(20f, 20f, Shader.TileMode.CLAMP));
        }
        ov.addView(pauseBlurBgView, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        View darkScrim = new View(this);
        darkScrim.setBackgroundColor(0x78000000);
        darkScrim.setClickable(false);
        ov.addView(darkScrim, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setGravity(Gravity.START | Gravity.TOP);
        col.setPadding(84, 52, 48, 36);

        pauseTitleText = new TextView(this);
        pauseTitleText.setText("PAUSED");
        pauseTitleText.setTextColor(0xFFF0F0F0);
        pauseTitleText.setTextSize(30f);
        pauseTitleText.setTypeface(Typeface.SERIF, Typeface.BOLD);
        pauseTitleText.setShadowLayer(4f, 2f, 2f, 0xFF000000);
        pauseTitleText.setPadding(0, 0, 0, 14);
        col.addView(pauseTitleText);

        View divider = new View(this);
        divider.setBackgroundColor(0xFFB81D1D);
        LinearLayout.LayoutParams lpDiv = new LinearLayout.LayoutParams(340, 2);
        lpDiv.bottomMargin = 20;
        col.addView(divider, lpDiv);

        LinearLayout.LayoutParams lpBtn = new LinearLayout.LayoutParams(360, ViewGroup.LayoutParams.WRAP_CONTENT);
        lpBtn.bottomMargin = 6;

        pauseResumeBtn = makePauseMenuButton("RESUME GAME", 0x99B81D1D);
        pauseResumeBtn.setOnClickListener(v -> setPaused(false));
        col.addView(pauseResumeBtn, lpBtn);
        Button settings = makePauseMenuButton("SETTINGS", 0x55181C22);

        col.addView(settings, lpBtn);

        pauseAudioBtn = makePauseMenuButton(isAudioMuted ? "AUDIO: OFF" : "AUDIO: ON", 0x55181C22);
        pauseAudioBtn.setOnClickListener(v -> {
            isAudioMuted = !isAudioMuted;
            pauseAudioBtn.setText(isAudioMuted ? "AUDIO: OFF" : "AUDIO: ON");
            savePersistentSettings();
            if (!isPaused) nativeSetAudioMuted(isAudioMuted);
        });

        pauseTpBtn = makePauseMenuButton(isThirdPerson ? "CAMERA: 3RD PERSON" : "CAMERA: 1ST PERSON", 0x55181C22);
        pauseTpBtn.setOnClickListener(v -> {
            isThirdPerson = nativeToggleThirdPerson();
            pauseTpBtn.setText(isThirdPerson ? "CAMERA: 3RD PERSON" : "CAMERA: 1ST PERSON");
            savePersistentSettings();
        });

        pauseSensBtn = makePauseMenuButton(
            sensLevel == 0 ? "SENSITIVITY: LOW" : (sensLevel == 1 ? "SENSITIVITY: MEDIUM" : "SENSITIVITY: HIGH"),
            0x55181C22);
        pauseSensBtn.setOnClickListener(v -> {
            sensLevel = (sensLevel + 1) % 3;
            if (sensLevel == 0) { lookSensitivity = 0.16f; pauseSensBtn.setText("SENSITIVITY: LOW"); }
            else if (sensLevel == 1) { lookSensitivity = 0.25f; pauseSensBtn.setText("SENSITIVITY: MEDIUM"); }
            else { lookSensitivity = 0.38f; pauseSensBtn.setText("SENSITIVITY: HIGH"); }
            savePersistentSettings();
        });

        pauseHudAlphaBtn = makePauseMenuButton(
            hudOpacityLevel == 0 ? "CONTROLS OPACITY: 100%" : (hudOpacityLevel == 1 ? "CONTROLS OPACITY: 75%" : "CONTROLS OPACITY: 50%"),
            0x55181C22);
        pauseHudAlphaBtn.setOnClickListener(v -> {
            hudOpacityLevel = (hudOpacityLevel + 1) % 3;
            applyHudOpacity();
            savePersistentSettings();
        });

        pauseModeBtn = makePauseMenuButton("MOVEMENT: PMOVE", 0x55181C22);
        pauseModeBtn.setOnClickListener(v -> {
            isNoclip = nativeToggleNoclip();
            updateMovementModeUi();
        });

        Button addPtsBtn = makePauseMenuButton("+10K PTS", 0xCC8A6D1C);
        addPtsBtn.setOnClickListener(v -> nativeAddTestPoints(10000));
        Button run = makePauseMenuButton(runLabel(), 0x55181C22);
        run.setOnClickListener(v -> {
            autoSprint = !autoSprint;
            run.setText(runLabel());
            savePersistentSettings();
        });
        Button aim = makePauseMenuButton(aimLabel(), 0x55181C22);
        aim.setOnClickListener(v -> {
            aimFire = !aimFire;
            aim.setText(aimLabel());
            savePersistentSettings();
        });
        Button edit = makePauseMenuButton("EDITAR", 0x55181C22);
        Button light = makePauseMenuButton(brightnessLabel(), 0x55181C22);
        light.setOnClickListener(v -> graphicsSettings.preview(restore -> showBrightness(light, restore)));
        settings.setOnClickListener(v -> graphicsSettings.show(
            new View[] {pauseAudioBtn, pauseTpBtn, pauseSensBtn, pauseHudAlphaBtn, light},
            new View[] {run, aim, edit},
            new View[] {pauseModeBtn, addPtsBtn}, restore -> {
                pauseOverlay.setVisibility(View.GONE);
                controls.edit(() -> {
                    pauseOverlay.setVisibility(View.VISIBLE);
                    restore.run();
                });
            }));

        pauseRestartBtn = makePauseMenuButton("RESTART LEVEL", 0x55181C22);
        pauseRestartBtn.setOnClickListener(v -> restartCurrentMap());
        col.addView(pauseRestartBtn, lpBtn);

        pauseExitBtn = makePauseMenuButton("QUIT", 0x552B1414);
        pauseExitBtn.setOnClickListener(v -> {
            setPaused(false);
            showMainMenu();
        });
        col.addView(pauseExitBtn, new LinearLayout.LayoutParams(360, ViewGroup.LayoutParams.WRAP_CONTENT));

        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(col);
        ov.addView(scroll, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.MATCH_PARENT, Gravity.START | Gravity.TOP));
        return ov;
    }

    // Authentic BO1 CG_DrawDamageDirectionIndicators renderer using decoded images/hit_direction.iwi
    private static class DamageDirOverlayView extends View {
        private Bitmap hitTex;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
        private final float[] angles = new float[4];
        private final float[] alphas = new float[4];
        private int count = 0;

        DamageDirOverlayView(android.content.Context ctx) {
            super(ctx);
        }

        void setHitBitmap(Bitmap bmp) {
            this.hitTex = bmp;
        }

        void updateSlots(JSONArray arr) {
            int n = 0;
            if (arr != null) {
                for (int i = 0; i < arr.length() && n < 4; ++i) {
                    JSONArray item = arr.optJSONArray(i);
                    if (item != null && item.length() >= 2) {
                        angles[n] = (float) item.optDouble(0, 0.0);
                        alphas[n] = (float) item.optDouble(1, 0.0);
                        if (alphas[n] > 0.01f) ++n;
                    }
                }
            }
            if (n != count || n > 0) {
                count = n;
                invalidate();
            }
        }

        @Override
        protected void onDraw(Canvas canvas) {
            if (count <= 0 || hitTex == null) return;
            final float cx = getWidth() * 0.5f;
            final float cy = getHeight() * 0.5f;
            // Exact BO1 virtual 480p proportions (cg_hudDamageIconWidth=128, Height=64, Offset=128)
            final float scale = getHeight() / 480.0f;
            final float halfW  = 64.0f * scale;
            final float h      = 64.0f * scale;
            final float radius = 115.0f * scale;
            final RectF dst = new RectF(-halfW, -(radius + h), halfW, -radius);
            for (int i = 0; i < count; ++i) {
                paint.setAlpha((int) (Math.max(0f, Math.min(1f, alphas[i])) * 255f));
                canvas.save();
                canvas.translate(cx, cy);
                // ps.damageYaw is knockback direction (attacker->victim), 180 deg opposite of attacker direction
                canvas.rotate(angles[i] + 180.0f);
                canvas.drawBitmap(hitTex, null, dst, paint);
                canvas.restore();
            }
        }
    }

    // Authentic BO1 2D server HudElem renderer (ps.hud.archival / ps.hud.current + cg_sp_hud + cg_draw_reticles + cg_newDraw_mp)
    // Uses real BO1 Font_s bitmap glyph atlas (ASSET_TYPE_FONT) when loaded.
    private final class ServerHudOverlayView extends View {
        private final Paint bmpPaint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
        private final Paint txtPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final HashMap<String, Bitmap> matCache = new HashMap<>();
        private final HashSet<String> missingMats = new HashSet<>();
        private final Rect srcRect = new Rect();
        private final RectF dstRect = new RectF();
        private JSONArray elems;

        // Authentic BO1 Font_s glyph table + atlas bitmap
        private final class Bo1Glyph {
            int x0, y0, dx, pw, ph;
            float s0, t0, s1, t1;
        }
        private Bitmap fontAtlas;
        private int fontPixelHeight = 32;
        private final Bo1Glyph[] fontGlyphs = new Bo1Glyph[256];

        ServerHudOverlayView(MainActivity ctx) {
            super(ctx);
            txtPaint.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD));
            txtPaint.setShadowLayer(4f, 2f, 2f, 0xCC000000);
        }

        void loadAuthenticBo1Font() {
            fontAtlas = null;
            for (int i = 0; i < fontGlyphs.length; ++i) fontGlyphs[i] = null;
            String raw = nativeGetBo1FontJson("fonts/bigFont");
            if (raw == null || raw.isEmpty()) raw = nativeGetBo1FontJson("fonts/normalFont");
            if (raw == null || raw.isEmpty()) raw = nativeGetBo1FontJson("");
            if (raw == null || raw.isEmpty()) return;
            try {
                JSONObject fj = new JSONObject(raw);
                String mat = fj.optString("mat", "");
                int h = fj.optInt("h", 32);
                JSONObject gObj = fj.optJSONObject("g");
                if (mat.isEmpty() || gObj == null) return;
                Bitmap atlas = decodeBo1Bitmap(mat);
                if (atlas == null) return;
                fontPixelHeight = Math.max(8, h);
                for (int ch = 32; ch < 256; ++ch) {
                    JSONArray arr = gObj.optJSONArray(String.valueOf(ch));
                    if (arr != null && arr.length() >= 9) {
                        Bo1Glyph g = new Bo1Glyph();
                        g.x0 = arr.optInt(0, 0);
                        g.y0 = arr.optInt(1, 0);
                        g.dx = arr.optInt(2, 8);
                        g.pw = arr.optInt(3, 0);
                        g.ph = arr.optInt(4, 0);
                        g.s0 = (float) arr.optDouble(5, 0.0);
                        g.t0 = (float) arr.optDouble(6, 0.0);
                        g.s1 = (float) arr.optDouble(7, 0.0);
                        g.t1 = (float) arr.optDouble(8, 0.0);
                        fontGlyphs[ch] = g;
                    }
                }
                fontAtlas = atlas;
                Log.i(TAG, "Authentic BO1 Font_s atlas ready: " + fj.optString("name", "?") + " (" + atlas.getWidth() + "x" + atlas.getHeight() + ", h=" + fontPixelHeight + ")");
            } catch (Exception e) {
                Log.w(TAG, "Failed parsing BO1 Font_s JSON: " + e.getMessage());
            }
        }

        private float measureBo1TextWidth(String txt, float pxSize) {
            final float sc = pxSize / (float) fontPixelHeight;
            float w = 0f;
            for (int i = 0; i < txt.length(); ++i) {
                int ch = txt.charAt(i);
                Bo1Glyph g = (ch >= 32 && ch < 256) ? fontGlyphs[ch] : fontGlyphs['?'];
                if (g == null) g = fontGlyphs[' '];
                w += (g != null ? g.dx : fontPixelHeight * 0.4f) * sc;
            }
            return w;
        }

        private void drawBo1FontPass(Canvas canvas, String txt, float startX, float baselineY, float pxSize, int r, int gCol, int b, int a) {
            final float sc = pxSize / (float) fontPixelHeight;
            final int aw = fontAtlas.getWidth();
            final int ah = fontAtlas.getHeight();
            bmpPaint.setAlpha(a);
            bmpPaint.setColorFilter(new PorterDuffColorFilter(Color.rgb(r, gCol, b), PorterDuff.Mode.MULTIPLY));
            float cx = startX;
            for (int i = 0; i < txt.length(); ++i) {
                int ch = txt.charAt(i);
                Bo1Glyph gl = (ch >= 32 && ch < 256) ? fontGlyphs[ch] : fontGlyphs['?'];
                if (gl == null) gl = fontGlyphs[' '];
                if (gl == null) { cx += fontPixelHeight * 0.4f * sc; continue; }
                if (gl.pw > 0 && gl.ph > 0) {
                    srcRect.set(
                        Math.max(0, Math.round(gl.s0 * aw)),
                        Math.max(0, Math.round(gl.t0 * ah)),
                        Math.min(aw, Math.round(gl.s1 * aw)),
                        Math.min(ah, Math.round(gl.t1 * ah)));
                    float gx = cx + gl.x0 * sc;
                    float gy = baselineY + gl.y0 * sc;
                    dstRect.set(gx, gy, gx + gl.pw * sc, gy + gl.ph * sc);
                    canvas.drawBitmap(fontAtlas, srcRect, dstRect, bmpPaint);
                }
                cx += gl.dx * sc;
            }
            bmpPaint.setColorFilter(null);
        }

        void updateElems(JSONArray arr) {
            this.elems = arr;
            invalidate();
        }

        private Bitmap getMaterialBitmap(String matName) {
            if (matName == null || matName.isEmpty()) return null;
            Bitmap cached = matCache.get(matName);
            if (cached != null) return cached;
            if (missingMats.contains(matName)) return null;
            Bitmap decoded = decodeBo1Bitmap(matName);
            if (decoded != null) {
                matCache.put(matName, decoded);
                return decoded;
            }
            missingMats.add(matName);
            return null;
        }

        private float applyX(float vx, int horzAlign, float w, float scale) {
            switch (horzAlign) {
                case 1:  return vx * scale;                                      // HORZ_LEFT
                case 2:  return vx * scale + w * 0.5f;                           // HORZ_CENTER
                case 3:  return vx * scale + w;                                  // HORZ_RIGHT
                case 4:  return vx * (w / 640.0f);                               // HORZ_FULLSCREEN
                case 5:  return vx;                                              // HORZ_NOSCALE
                case 7:  return vx * scale + w * 0.5f;                           // HORZ_CENTER_SAFEAREA
                case 8:  return vx * scale + w * 0.04f;                          // HORZ_LEFT_SAFEAREA
                case 9:  return vx * scale + w * 0.5f;                           // HORZ_CENTER_TWEAK
                case 10: return vx * scale + w * 0.96f;                          // HORZ_RIGHT_SAFEAREA
                default: return vx * scale + Math.max(0f, (w - 640.0f * scale) * 0.5f); // HORZ_SUBLEFT
            }
        }

        private float applyY(float vy, int vertAlign, float h, float scale) {
            switch (vertAlign) {
                case 1:  return vy * scale;                                      // VERT_TOP
                case 2:  return vy * scale + h * 0.5f;                           // VERT_MIDDLE
                case 3:  return vy * scale + h;                                  // VERT_BOTTOM
                case 4:  return vy * (h / 480.0f);                               // VERT_FULLSCREEN
                case 5:  return vy;                                              // VERT_NOSCALE
                case 7:  return vy * scale + h * 0.5f;                           // VERT_CENTER_SAFEAREA
                case 8:  return vy * scale + h * 0.04f;                          // VERT_TOP_SAFEAREA
                case 9:  return vy * scale + h * 0.5f;                           // VERT_MIDDLE_TWEAK
                case 10: return vy * scale + h * 0.96f;                          // VERT_BOTTOM_SAFEAREA
                default: return vy * scale;                                      // VERT_SUBTOP
            }
        }

        @Override
        protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            if (elems == null || elems.length() == 0) return;
            final float w = getWidth();
            final float h = getHeight();
            if (w <= 0f || h <= 0f) return;
            final float scale = h / 480.0f;
            final float[] alignScale = { 0.0f, 0.5f, 1.0f };

            for (int i = 0; i < elems.length(); ++i) {
                JSONObject e = elems.optJSONObject(i);
                if (e == null) continue;
                final int type = e.optInt("t", 0);
                final int ao   = e.optInt("ao", 0);
                final int as   = e.optInt("as", 0);
                final int alignX    = Math.min(2, (ao >> 2) & 3);
                final int alignY    = Math.min(2, ao & 3);
                final int horzAlign = (as >> 4) & 0xF;
                final int vertAlign = as & 0xF;
                final float vx = (float) e.optDouble("x", 0.0);
                final float vy = (float) e.optDouble("y", 0.0);
                JSONArray c = e.optJSONArray("c");
                final int cr = (c != null && c.length() >= 4) ? c.optInt(0, 255) : 255;
                final int cg = (c != null && c.length() >= 4) ? c.optInt(1, 255) : 255;
                final int cb = (c != null && c.length() >= 4) ? c.optInt(2, 255) : 255;
                final int ca = (c != null && c.length() >= 4) ? c.optInt(3, 255) : 255;
                if (ca <= 1) continue;

                if (type == 8) {
                    final String mat = e.optString("m", "");
                    final Bitmap bmp = getMaterialBitmap(mat);
                    if (bmp == null) continue;
                    final float ew = (float) e.optDouble("w", 0.0);
                    final float eh = (float) e.optDouble("h", 0.0);
                    if (ew <= 0.5f || eh <= 0.5f) continue;
                    final float rw = (horzAlign == 4) ? ew * (w / 640.0f) : ew * scale;
                    final float rh = (vertAlign == 4) ? eh * (h / 480.0f) : eh * scale;
                    final float rx = applyX(vx, horzAlign, w, scale) - rw * alignScale[alignX];
                    final float ry = applyY(vy, vertAlign, h, scale) - rh * alignScale[alignY];
                    dstRect.set(rx, ry, rx + rw, ry + rh);
                    bmpPaint.setAlpha(ca);
                    if (cr != 255 || cg != 255 || cb != 255) {
                        bmpPaint.setColorFilter(new PorterDuffColorFilter(Color.rgb(cr, cg, cb), PorterDuff.Mode.MULTIPLY));
                    } else {
                        bmpPaint.setColorFilter(null);
                    }
                    final float rot = (float) e.optDouble("r", 0.0);
                    if (Math.abs(rot) > 0.1f) {
                        canvas.save();
                        canvas.rotate(rot, rx + rw * 0.5f, ry + rh * 0.5f);
                        canvas.drawBitmap(bmp, null, dstRect, bmpPaint);
                        canvas.restore();
                    } else {
                        canvas.drawBitmap(bmp, null, dstRect, bmpPaint);
                    }
                } else if (type == 1 || type == 2) {
                    final String txt = e.optString("s", "");
                    if (txt.isEmpty()) continue;
                    final float fs = (float) e.optDouble("fs", 1.0);
                    // Authentic BO1 base font height (0.25 * 48 = 12 virtual units from cg_hudelem.cpp:1113)
                    final float pxSize = Math.max(12f, 12.0f * fs * scale);
                    final boolean useBitmapFont = (fontAtlas != null && pxSize <= 72f);
                    if (useBitmapFont) {
                        final float tw = measureBo1TextWidth(txt, pxSize);
                        final float th = pxSize;
                        final float rx = applyX(vx, horzAlign, w, scale) - tw * alignScale[alignX];
                        final float ry = Math.max(th * 0.90f, applyY(vy, vertAlign, h, scale) - th * alignScale[alignY] + th * 0.85f);
                        // Authentic BO1 ITEM_TEXTSTYLE_SHADOWED (shadow pass + colored foreground pass)
                        final float sh = Math.max(1.5f, pxSize * 0.055f);
                        drawBo1FontPass(canvas, txt, rx + sh, ry + sh, pxSize, 0, 0, 0, (int) (ca * 0.80f));
                        drawBo1FontPass(canvas, txt, rx, ry, pxSize, cr, cg, cb, ca);
                    } else {
                        txtPaint.setTextSize(pxSize);
                        txtPaint.setColor(Color.argb(ca, cr, cg, cb));
                        final float tw = txtPaint.measureText(txt);
                        final float th = pxSize;
                        final float rx = applyX(vx, horzAlign, w, scale) - tw * alignScale[alignX];
                        final float ry = Math.max(th * 0.90f, applyY(vy, vertAlign, h, scale) - th * alignScale[alignY] + th * 0.85f);
                        canvas.drawText(txt, rx, ry, txtPaint);
                    }
                }
            }
        }
    }

    private Bitmap decodeBo1Bitmap(String iwiName) {
        int[] packed = nativeGetBo1UiTexture(iwiName);
        if (packed == null || packed.length < 3) return null;
        int w = packed[0], h = packed[1];
        if (w <= 0 || h <= 0 || packed.length < 2 + w * h) return null;
        return Bitmap.createBitmap(packed, 2, w, w, h, Bitmap.Config.ARGB_8888);
    }

    private void loadAuthenticBo1UiAssets() {
        Bitmap lowHp = decodeBo1Bitmap("overlay_low_health");
        if (lowHp != null && lowHealthOverlayView != null) {
            lowHealthOverlayView.setImageBitmap(lowHp);
        }
        Bitmap hitDir = decodeBo1Bitmap("hit_direction");
        if (hitDir != null && damageDirView != null) {
            damageDirView.setHitBitmap(hitDir);
        }
        if (serverHudView != null) {
            serverHudView.loadAuthenticBo1Font();
        }
        if (pauseResumeBtn != null) {
            pauseResumeBtn.setText(nativeGetBo1Localize("MENU_RESUMEGAME_CAPS", "RESUME GAME"));
        }
        if (pauseRestartBtn != null) {
            pauseRestartBtn.setText(nativeGetBo1Localize("MENU_RESTART_LEVEL_CAPS", "RESTART LEVEL"));
        }
        if (pauseExitBtn != null) {
            pauseExitBtn.setText(nativeGetBo1Localize("MENU_QUIT_CAPS", "QUIT"));
        }
    }

    private void capturePauseBlurBackground() {
        if (Build.VERSION.SDK_INT < 24 || surfaceView == null || pauseBlurBgView == null) return;
        int w = surfaceView.getWidth();
        int h = surfaceView.getHeight();
        if (w <= 0 || h <= 0) return;
        int bw = Math.max(160, w / 3);
        int bh = Math.max(90, h / 3);
        try {
            if (pauseBlurBitmap == null || pauseBlurBitmap.getWidth() != bw || pauseBlurBitmap.getHeight() != bh) {
                pauseBlurBitmap = Bitmap.createBitmap(bw, bh, Bitmap.Config.ARGB_8888);
            }
            PixelCopy.request(surfaceView, pauseBlurBitmap, copyResult -> {
                if (copyResult == PixelCopy.SUCCESS && isPaused && pauseBlurBgView != null) {
                    pauseBlurBgView.setImageBitmap(pauseBlurBitmap);
                    pauseBlurBgView.setVisibility(View.VISIBLE);
                }
            }, uiHandler);
        } catch (Exception ignored) {
        }
    }

    private FrameLayout buildGameOverOverlay() {
        // Authentic BO1 GSC draws "GAME OVER / You Survived X Rounds" in the center via ps.hud;
        // provide only touch Restart/Quit buttons along the bottom edge so mobile players can restart cleanly.
        FrameLayout ov = new FrameLayout(this);
        ov.setClickable(false);

        LinearLayout btns = new LinearLayout(this);
        btns.setOrientation(LinearLayout.HORIZONTAL);
        btns.setPadding(24, 12, 24, 32);

        Button retry = makePauseMenuButton("RESTART LEVEL", 0xEEB81D1D);
        retry.setOnClickListener(v -> restartCurrentMap());
        btns.addView(retry, new LinearLayout.LayoutParams(240, ViewGroup.LayoutParams.WRAP_CONTENT));

        Button menu = makePauseMenuButton("QUIT", 0xCC263238);
        menu.setOnClickListener(v -> showMainMenu());
        LinearLayout.LayoutParams lpM = new LinearLayout.LayoutParams(200, ViewGroup.LayoutParams.WRAP_CONTENT);
        lpM.leftMargin = 16;
        btns.addView(menu, lpM);

        ov.addView(btns, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL));
        return ov;
    }

    private Button makePauseMenuButton(String label, int bgColor) {
        Button b = new Button(this);
        b.setText(label);
        b.setTextColor(0xFFE6E6E6);
        b.setTextSize(14f);
        b.setTypeface(Typeface.SERIF, Typeface.BOLD);
        b.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
        b.setBackgroundColor(bgColor);
        b.setPadding(24, 14, 24, 14);
        return b;
    }

    private void restartCurrentMap() {
        if (!loadingMap.compareAndSet(false, true)) return;
        setPaused(false);
        if (gameOverOverlay != null) gameOverOverlay.setVisibility(View.GONE);
        new Thread(() -> {
            boolean ok = false;
            try {
                ok = nativeRestartLevel();
            } finally {
                loadingMap.set(false);
            }
            final boolean restarted = ok;
            uiHandler.post(() -> {
                if (restarted) {
                    crouchToggle = proneToggle = false;
                    updateStanceButtonsUi();
                    nativeSetPaused(false);
                    nativeSetAudioMuted(isAudioMuted);
                    updateHudFromNative();
                } else {
                    new Bo1Bridge().launchMap(currentZone, currentSlug, currentTitle);
                }
            });
        }, "bo1-map-restart").start();
    }

    private void setPaused(boolean paused) {
        if (paused) resetHudTouches();
        isPaused = paused;
        nativeSetPaused(paused);
        if (!paused) {
            nativeSetAudioMuted(isAudioMuted);
            if (pauseBlurBgView != null) pauseBlurBgView.setVisibility(View.GONE);
        } else {
            moveForward = moveRight = moveUp = 0f;
            pushMove();
            capturePauseBlurBackground();
            if (pauseTitleText != null) {
                pauseTitleText.setText(nativeGetBo1Localize("MENU_PAUSED_CAP", "PAUSED"));
            }
        }
        if (pauseOverlay != null) {
            pauseOverlay.setVisibility(paused ? View.VISIBLE : View.GONE);
        }
    }

    private Button makeHudButton(String label, int bgColor) {
        Button b = new Button(this);
        b.setText(label);
        b.setTextColor(Color.WHITE);
        b.setTextSize(12f);
        b.setBackgroundColor(bgColor);
        b.setPadding(22, 12, 22, 12);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.rightMargin = 8;
        b.setLayoutParams(lp);
        return b;
    }

    private android.graphics.drawable.Drawable hudImage(String name) {
        try (java.io.InputStream stream = getAssets().open("hud/" + name + ".png")) {
            return new android.graphics.drawable.BitmapDrawable(getResources(),
                android.graphics.BitmapFactory.decodeStream(stream));
        } catch (java.io.IOException e) {
            throw new IllegalStateException(name, e);
        }
    }

    private Button hudIcon(String name, String description) {
        Button b = new Button(this) {
            @Override protected void drawableStateChanged() {
                super.drawableStateChanged();
                if (getBackground() == null) return;
                if (isSelected() || isActivated() || isPressed())
                    getBackground().setColorFilter(isActivated() ? 0xffffb35c : 0xff70f5db,
                        android.graphics.PorterDuff.Mode.MULTIPLY);
                else getBackground().clearColorFilter();
            }
        };
        b.setBackground(hudImage(name));
        b.setContentDescription(description);
        b.setStateListAnimator(null);
        b.setElevation(0);
        b.setPadding(0, 0, 0, 0);
        return b;
    }

    private final class DualTouch implements View.OnTouchListener {
        private final boolean grenade;
        private View target;
        private boolean held;
        private final Runnable hold = this::hold;

        DualTouch(boolean grenade) { this.grenade = grenade; }

        private void hold() {
            if (target == null || held || isPaused || !inGame) return;
            held = true;
            if (grenade) nativeSetButton(10, true);
            else toggleStance(true);
        }

        void cancel() {
            if (target == null) return;
            target.removeCallbacks(hold);
            target.setPressed(false);
            if (held && grenade) nativeSetButton(10, false);
            target = null;
            held = false;
        }

        @Override public boolean onTouch(View v, MotionEvent ev) {
            switch (ev.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    if (isPaused || !inGame) break;
                    target = v;
                    v.setPressed(true);
                    v.postDelayed(hold, 350);
                    break;
                case MotionEvent.ACTION_UP:
                    if (target != null && !held && !isPaused && inGame) {
                        if (grenade) {
                            // Keep the tap visible across native input sampling.
                            v.removeCallbacks(releaseFrag);
                            nativeSetButton(9, true);
                            v.postDelayed(releaseFrag, 120);
                        } else toggleStance(false);
                    }
                    cancel();
                    break;
                case MotionEvent.ACTION_CANCEL:
                    cancel();
                    break;
            }
            return true;
        }
    }

    private String runLabel() { return "CORRER CON JOYSTICK: " + (autoSprint ? "ON" : "OFF"); }
    private String aimLabel() { return "APUNTAR Y DISPARAR: " + (aimFire ? "ON" : "OFF"); }

    private void syncSprint() {
        nativeSetButton(1, stickSprint || manualSprint || padSprint);
        sprintBtn.setSelected(stickSprint);
    }

    private void syncWeapons() {
        nativeSetButton(12, fireAim); // Hold: the engine gates attack on completed ADS.
        nativeSetButton(8, adsToggle || gamepadAdsHeld);
        nativeSetButton(4, touchFire || gamepadFireHeld);
        adsBtn.setSelected(adsToggle || fireAim);
    }

    private void dragCamera(float dx, float dy) {
        nativeAddLookDelta(-dx * lookSensitivity, dy * lookSensitivity);
    }

    // Each button keeps its own pointer while other fingers operate the joystick or HUD.
    private void enableLookDrag(Button button, View.OnTouchListener action) {
        button.setOnTouchListener(new View.OnTouchListener() {
            private int pointer = -1;
            private float lastX, lastY;

            @Override public boolean onTouch(View v, MotionEvent ev) {
                int type = ev.getActionMasked();
                if (type == MotionEvent.ACTION_DOWN) {
                    if (isPaused || !inGame) return false;
                    pointer = ev.getPointerId(0);
                    lastX = ev.getX();
                    lastY = ev.getY();
                    v.setPressed(true);
                    return action.onTouch(v, ev);
                }
                if (pointer == -1) return true;
                int index = ev.findPointerIndex(pointer);
                if (type == MotionEvent.ACTION_MOVE && index >= 0) {
                    float x = ev.getX(index), y = ev.getY(index);
                    if (inGame && !isPaused) dragCamera(x - lastX, y - lastY);
                    lastX = x;
                    lastY = y;
                } else if (type == MotionEvent.ACTION_CANCEL || type == MotionEvent.ACTION_UP ||
                        (type == MotionEvent.ACTION_POINTER_UP && index == ev.getActionIndex())) {
                    pointer = -1;
                    v.setPressed(false);
                    if (type != MotionEvent.ACTION_POINTER_UP) return action.onTouch(v, ev);
                    MotionEvent up = MotionEvent.obtain(ev);
                    up.setAction(MotionEvent.ACTION_UP);
                    action.onTouch(v, up);
                    up.recycle();
                }
                return true;
            }
        });
    }

    private boolean handleFire(View v, MotionEvent event) {
        switch (event.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                if (isPaused || !inGame) break;
                fireDown = true;
                v.setPressed(true);
                if (aimFire) uiHandler.postDelayed(aimAndFire, 220);
                else {
                    touchFire = true;
                    syncWeapons();
                }
                break;
            case MotionEvent.ACTION_CANCEL:
            case MotionEvent.ACTION_UP:
                v.setPressed(false);
                uiHandler.removeCallbacks(aimAndFire);
                if (!fireDown) break;
                fireDown = false;
                boolean tap = aimFire && !fireAim && event.getActionMasked() == MotionEvent.ACTION_UP;
                fireAim = false;
                touchFire = tap;
                uiHandler.removeCallbacks(endShot);
                syncWeapons();
                if (tap) uiHandler.postDelayed(endShot, 70);
                break;
        }
        return true;
    }

    private void resetHudTouches() {
        uiHandler.removeCallbacks(aimAndFire);
        uiHandler.removeCallbacks(endShot);
        fireDown = fireAim = touchFire = false;
        manualSprint = stickSprint = false;
        syncWeapons();
        syncSprint();
        grenadeTouch.cancel();
        stanceTouch.cancel();
        if (stick != null) stick.setVisibility(View.GONE);
        movePointerId = lookPointerId = -1;
        moveForward = moveRight = 0;
        if (hudOverlay != null) {
            hudOverlay.removeCallbacks(releaseFrag);
            releaseFrag.run();
        }
    }

    private void toggleStance(boolean prone) {
        proneToggle = prone && !proneToggle;
        crouchToggle = !prone && !crouchToggle;
        nativeSetButton(2, crouchToggle);
        nativeSetButton(3, proneToggle);
        updateStanceButtonsUi();
    }

    private void updateStanceButtonsUi() {
        if (crouchBtn == null) return;
        crouchBtn.setSelected(crouchToggle);
        crouchBtn.setActivated(proneToggle);
    }

    private void updateMovementModeUi() {
        if (pauseModeBtn != null) {
            pauseModeBtn.setText(isNoclip ? "MOVEMENT: NOCLIP" : "MOVEMENT: PMOVE");
        }
        applyHudOpacity();
        if (!isNoclip && moveUp != 0f) {
            moveUp = 0f;
            pushMove();
        }
    }

    private FrameLayout buildLoadingScreenOverlay() {
        // Authentic BO1 Zombies loading screen: fullscreen story video (<zone>_load.webm) + audio +
        // static loadscreen_<zone>.webp backdrop + "LOADING..." dots (cg_info.cpp) -> pulsing "TAP TO CONTINUE".
        FrameLayout ov = new FrameLayout(this);
        ov.setBackgroundColor(Color.BLACK);
        ov.setClickable(true);
        ov.setFocusable(true);

        loadingBgArtView = new ImageView(this);
        loadingBgArtView.setScaleType(ImageView.ScaleType.CENTER_CROP);
        ov.addView(loadingBgArtView, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        loadingVideoView = new TextureView(this);
        loadingVideoView.setSurfaceTextureListener(new TextureView.SurfaceTextureListener() {
            @Override
            public void onSurfaceTextureAvailable(SurfaceTexture st, int width, int height) {
                loadingVideoSurface = new Surface(st);
                if (loadingScreenVisible && pendingLoadingVideoPath != null) {
                    startLoadingVideoPlayback(pendingLoadingVideoPath);
                }
            }
            @Override
            public void onSurfaceTextureSizeChanged(SurfaceTexture st, int width, int height) {}
            @Override
            public boolean onSurfaceTextureDestroyed(SurfaceTexture st) {
                releaseLoadingVideoPlayer();
                if (loadingVideoSurface != null) {
                    loadingVideoSurface.release();
                    loadingVideoSurface = null;
                }
                return true;
            }
            @Override
            public void onSurfaceTextureUpdated(SurfaceTexture st) {}
        });
        ov.addView(loadingVideoView, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        // Subtle dark footer bar for authentic BO1 map title + loading/continue prompt
        FrameLayout footer = new FrameLayout(this);
        footer.setBackgroundColor(0x99000000);
        footer.setPadding(44, 18, 44, 22);

        loadingMapTitleText = new TextView(this);
        loadingMapTitleText.setTextColor(0xFFD8DEE9);
        loadingMapTitleText.setTextSize(16f);
        loadingMapTitleText.setTypeface(Typeface.SERIF, Typeface.BOLD);
        loadingMapTitleText.setShadowLayer(4f, 1f, 1f, 0xFF000000);
        footer.addView(loadingMapTitleText, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            Gravity.START | Gravity.CENTER_VERTICAL));

        loadingStatusText = new TextView(this);
        loadingStatusText.setTextColor(0xFFFFE082);
        loadingStatusText.setTextSize(17f);
        loadingStatusText.setTypeface(Typeface.SERIF, Typeface.BOLD);
        loadingStatusText.setShadowLayer(4f, 2f, 2f, 0xFF000000);
        loadingStatusText.setText("LOADING...");
        footer.addView(loadingStatusText, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            Gravity.END | Gravity.CENTER_VERTICAL));

        ov.addView(footer, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM));

        // Minimalist 60% centered white progress line with status text directly above it (no dark box)
        final float dm = getResources().getDisplayMetrics().density;
        final int screenW = Math.max(
            getResources().getDisplayMetrics().widthPixels,
            getResources().getDisplayMetrics().heightPixels);
        final int barWidthPx = Math.round(screenW * 0.60f);

        loadingDlPanel = new LinearLayout(this);
        loadingDlPanel.setOrientation(LinearLayout.VERTICAL);
        loadingDlPanel.setGravity(Gravity.CENTER_HORIZONTAL);
        loadingDlPanel.setVisibility(View.GONE);

        loadingDlDetailText = new TextView(this);
        loadingDlDetailText.setTextColor(0xFFF2F5FA);
        loadingDlDetailText.setTextSize(12.5f);
        loadingDlDetailText.setTypeface(Typeface.SANS_SERIF, Typeface.BOLD);
        loadingDlDetailText.setGravity(Gravity.CENTER_HORIZONTAL);
        loadingDlDetailText.setSingleLine(true);
        loadingDlDetailText.setShadowLayer(4f, 0f, 1.5f, 0xEE000000);
        loadingDlDetailText.setPadding(0, 0, 0, Math.round(7 * dm));
        loadingDlPanel.addView(loadingDlDetailText, new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        FrameLayout lineTrack = new FrameLayout(this);
        lineTrack.setBackgroundColor(0x44FFFFFF);
        loadingDlLineFill = new View(this);
        loadingDlLineFill.setBackgroundColor(0xFFFFFFFF);
        lineTrack.addView(loadingDlLineFill, new FrameLayout.LayoutParams(
            0, ViewGroup.LayoutParams.MATCH_PARENT, Gravity.START));
        loadingDlPanel.addView(lineTrack, new LinearLayout.LayoutParams(
            barWidthPx, Math.max(3, Math.round(3.5f * dm))));

        FrameLayout.LayoutParams dlLp = new FrameLayout.LayoutParams(
            barWidthPx, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        dlLp.setMargins(0, 0, 0, Math.round(62 * dm));
        ov.addView(loadingDlPanel, dlLp);

        // Top-right CANCEL button during dynamic download (preserves .part progress)
        loadingCancelBtn = new Button(this);
        loadingCancelBtn.setText("CANCELAR");
        loadingCancelBtn.setTextSize(11f);
        loadingCancelBtn.setTextColor(Color.WHITE);
        loadingCancelBtn.setTypeface(Typeface.DEFAULT_BOLD);
        loadingCancelBtn.setBackgroundColor(Color.argb(195, 140, 38, 38));
        loadingCancelBtn.setPadding(22, 8, 22, 8);
        loadingCancelBtn.setVisibility(View.GONE);
        loadingCancelBtn.setOnClickListener(v -> {
            if (loadingCredModal != null && loadingCredModal.getVisibility() == View.VISIBLE) {
                cancelCredentialPromptFromUi();
            } else if (dataDownloader != null) {
                dataDownloader.cancel();
            }
        });
        FrameLayout.LayoutParams cLp = new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            Gravity.TOP | Gravity.END);
        cLp.setMargins(0, 18, 22, 0);
        ov.addView(loadingCancelBtn, cLp);

        loadingCredModal = buildCredentialModal(dm, screenW);
        ov.addView(loadingCredModal, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        ov.setOnClickListener(v -> {
            if (loadingScreenVisible && loadingReadyToContinue) {
                enterGameAfterLoadingScreen();
            }
        });
        return ov;
    }

    private FrameLayout buildCredentialModal(float dm, int screenW) {
        FrameLayout modal = new FrameLayout(this);
        modal.setBackgroundColor(0xD0000000);
        modal.setClickable(true);
        modal.setFocusable(true);
        modal.setVisibility(View.GONE);

        LinearLayout panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setClickable(true);
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(0xF014171A);
        bg.setCornerRadius(9 * dm);
        bg.setStroke(Math.max(1, Math.round(1 * dm)), 0x44FFFFFF);
        panel.setBackground(bg);
        int padH = Math.round(16 * dm);
        int padV = Math.round(10 * dm);
        panel.setPadding(padH, padV, padH, padV);

        TextView title = new TextView(this);
        title.setText("DESCARGAR ASSETS");
        title.setTextColor(Color.WHITE);
        title.setTextSize(15f);
        title.setTypeface(Typeface.SANS_SERIF, Typeface.BOLD);
        panel.addView(title, new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        loadingCredInfoText = new TextView(this);
        loadingCredInfoText.setTextColor(0xFFD8DEE9);
        loadingCredInfoText.setTextSize(11.5f);
        loadingCredInfoText.setTypeface(Typeface.SANS_SERIF);
        loadingCredInfoText.setPadding(0, Math.round(3 * dm), 0, Math.round(2 * dm));
        panel.addView(loadingCredInfoText, new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        loadingCredDevNotice = new TextView(this);
        loadingCredDevNotice.setText("MODO DEV: se conservan el secret y el code integrados; solo se pide el App Key.");
        loadingCredDevNotice.setTextColor(0xFFFFD54F);
        loadingCredDevNotice.setTextSize(11f);
        loadingCredDevNotice.setTypeface(Typeface.SANS_SERIF, Typeface.BOLD);
        loadingCredDevNotice.setPadding(0, Math.round(2 * dm), 0, Math.round(2 * dm));
        loadingCredDevNotice.setVisibility(View.GONE);
        panel.addView(loadingCredDevNotice, new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        loadingCredAppKeyEdit = makeCredentialInput("App Key de tu app de Dropbox", false, dm);
        panel.addView(makeCredentialFieldRow("APP KEY", loadingCredAppKeyEdit, dm),
            new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        loadingCredSecretEdit = makeCredentialInput("Secret de tu app de Dropbox", true, dm);
        loadingCredSecretRow = makeCredentialFieldRow("SECRET", loadingCredSecretEdit, dm);
        panel.addView(loadingCredSecretRow,
            new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        loadingCredTokenEdit = makeCredentialInput("Code de acceso offline o refresh token", true, dm);
        loadingCredTokenRow = makeCredentialFieldRow("CODE", loadingCredTokenEdit, dm);
        panel.addView(loadingCredTokenRow,
            new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        loadingCredErrorText = new TextView(this);
        loadingCredErrorText.setTextColor(0xFFFF6B6B);
        loadingCredErrorText.setTextSize(11f);
        loadingCredErrorText.setTypeface(Typeface.SANS_SERIF, Typeface.BOLD);
        loadingCredErrorText.setPadding(0, Math.round(4 * dm), 0, 0);
        loadingCredErrorText.setVisibility(View.GONE);
        panel.addView(loadingCredErrorText, new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        LinearLayout btnRow = new LinearLayout(this);
        btnRow.setOrientation(LinearLayout.HORIZONTAL);
        btnRow.setGravity(Gravity.CENTER_VERTICAL);
        btnRow.setPadding(0, Math.round(6 * dm), 0, 0);

        loadingCredAcceptBtn = new Button(this);
        loadingCredAcceptBtn.setText("ACEPTAR");
        loadingCredAcceptBtn.setAllCaps(false);
        loadingCredAcceptBtn.setTextSize(12.5f);
        loadingCredAcceptBtn.setTextColor(Color.WHITE);
        loadingCredAcceptBtn.setTypeface(Typeface.DEFAULT_BOLD);
        loadingCredAcceptBtn.setBackgroundColor(0xFF2E6B3A);
        loadingCredAcceptBtn.setPadding(Math.round(10 * dm), 0, Math.round(10 * dm), 0);
        loadingCredAcceptBtn.setMinHeight(0);
        loadingCredAcceptBtn.setMinimumHeight(0);
        loadingCredAcceptBtn.setOnClickListener(v -> submitCredentialModal());
        LinearLayout.LayoutParams accLp = new LinearLayout.LayoutParams(0, Math.round(34 * dm), 1.6f);
        accLp.setMargins(0, 0, Math.round(8 * dm), 0);
        btnRow.addView(loadingCredAcceptBtn, accLp);

        loadingCredDevBtn = new Button(this);
        loadingCredDevBtn.setText("DEV");
        loadingCredDevBtn.setAllCaps(false);
        loadingCredDevBtn.setTextSize(12.5f);
        loadingCredDevBtn.setTypeface(Typeface.DEFAULT_BOLD);
        loadingCredDevBtn.setPadding(Math.round(10 * dm), 0, Math.round(10 * dm), 0);
        loadingCredDevBtn.setMinHeight(0);
        loadingCredDevBtn.setMinimumHeight(0);
        loadingCredDevBtn.setOnClickListener(v -> toggleCredentialDevMode());
        btnRow.addView(loadingCredDevBtn, new LinearLayout.LayoutParams(0, Math.round(34 * dm), 1f));
        panel.addView(btnRow, new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        int panelW = Math.min(Math.round(screenW * 0.68f), Math.round(640 * dm));
        FrameLayout.LayoutParams panelLp = new FrameLayout.LayoutParams(
            panelW, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER);
        android.widget.ScrollView scroll = new android.widget.ScrollView(this);
        scroll.addView(panel);
        modal.addView(scroll, panelLp);
        applyCredentialDevModeUi();
        return modal;
    }

    private EditText makeCredentialInput(String hint, boolean obscure, float dm) {
        EditText et = new EditText(this);
        et.setHint(hint);
        et.setHintTextColor(0x88FFFFFF);
        et.setTextColor(Color.WHITE);
        et.setTextSize(12.5f);
        et.setSingleLine(true);
        et.setTypeface(Typeface.SANS_SERIF);
        et.setSaveEnabled(false);
        et.setInputType(obscure ? (InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD)
                                : InputType.TYPE_CLASS_TEXT);
        et.setBackgroundColor(0xFF23282E);
        et.setPadding(Math.round(8 * dm), 0, Math.round(8 * dm), 0);
        et.setMinHeight(0);
        et.setMinimumHeight(0);
        return et;
    }

    private LinearLayout makeCredentialFieldRow(String label, EditText edit, float dm) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.VERTICAL);
        TextView tv = new TextView(this);
        tv.setText(label);
        tv.setTextColor(0xFFB8C2CC);
        tv.setTextSize(10.5f);
        tv.setTypeface(Typeface.SANS_SERIF, Typeface.BOLD);
        tv.setPadding(0, Math.round(4 * dm), 0, Math.round(1 * dm));
        row.addView(tv, new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        row.addView(edit, new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, Math.round(30 * dm)));
        return row;
    }

    private void applyCredentialDevModeUi() {
        if (loadingCredSecretRow != null) {
            loadingCredSecretRow.setVisibility(loadingCredDevMode ? View.GONE : View.VISIBLE);
        }
        if (loadingCredTokenRow != null) {
            loadingCredTokenRow.setVisibility(loadingCredDevMode ? View.GONE : View.VISIBLE);
        }
        if (loadingCredDevNotice != null) {
            loadingCredDevNotice.setVisibility(loadingCredDevMode ? View.VISIBLE : View.GONE);
        }
        if (loadingCredDevBtn != null) {
            loadingCredDevBtn.setBackgroundColor(loadingCredDevMode ? 0xFFFFD54F : 0xFF3A3F46);
            loadingCredDevBtn.setTextColor(loadingCredDevMode ? 0xFF14171A : 0xFFFFD54F);
        }
    }

    private void toggleCredentialDevMode() {
        loadingCredDevMode = !loadingCredDevMode;
        applyCredentialDevModeUi();
        if (loadingCredErrorText != null) loadingCredErrorText.setVisibility(View.GONE);
        if (loadingCredAppKeyEdit != null) loadingCredAppKeyEdit.requestFocus();
        Log.i(TAG, "[DROPBOX-CRED] Modo formulario: " + (loadingCredDevMode ? "DEV (solo App Key)" : "usuario (App Key + Secret + Code)"));
    }

    private void showCredentialError(String message) {
        if (loadingCredErrorText != null) {
            loadingCredErrorText.setText(message);
            loadingCredErrorText.setVisibility(View.VISIBLE);
        }
    }

    private void showCredentialModal(String zone, String title, String error) {
        if (loadingCredModal == null) return;
        loadingCredDevMode = false;
        applyCredentialDevModeUi();
        if (loadingCredInfoText != null) {
            loadingCredInfoText.setText("Faltan archivos para " + (title != null ? title : zone)
                + ". Copia tus propios assets en la ruta interna " + BO1_DATA_ROOT
                + " y pulsa Aceptar sin rellenar los campos, o conecta tu app de Dropbox con los assets en /data.");
        }
        if (loadingCredAppKeyEdit != null) loadingCredAppKeyEdit.setText("");
        if (loadingCredSecretEdit != null) loadingCredSecretEdit.setText("");
        if (loadingCredTokenEdit != null) loadingCredTokenEdit.setText("");
        if (loadingCredErrorText != null) {
            if (error != null && !error.isEmpty()) {
                loadingCredErrorText.setText(error);
                loadingCredErrorText.setVisibility(View.VISIBLE);
            } else {
                loadingCredErrorText.setVisibility(View.GONE);
            }
        }
        if (loadingCancelBtn != null) loadingCancelBtn.setVisibility(View.GONE);
        loadingCredModal.setVisibility(View.VISIBLE);
        loadingCredModal.bringToFront();
        Log.i(TAG, "[DROPBOX-CRED] Modal mostrado para " + zone + (error != null && !error.isEmpty() ? " (con aviso previo)" : ""));
    }

    private void hideCredentialModal() {
        if (loadingCredModal == null) return;
        android.view.inputmethod.InputMethodManager keyboard =
                (android.view.inputmethod.InputMethodManager) getSystemService(INPUT_METHOD_SERVICE);
        if (keyboard != null && loadingCredModal.getVisibility() == View.VISIBLE) {
            keyboard.hideSoftInputFromWindow(loadingCredModal.getWindowToken(), 0);
        }
        loadingCredModal.setVisibility(View.GONE);
        loadingCredSecretEdit.setText("");
        loadingCredTokenEdit.setText("");
        loadingCredAppKeyEdit.setText("");
    }

    private void submitCredentialModal() {
        String appKey = loadingCredAppKeyEdit != null ? loadingCredAppKeyEdit.getText().toString().trim() : "";
        String secret = loadingCredSecretEdit != null ? loadingCredSecretEdit.getText().toString().trim() : "";
        String token  = loadingCredTokenEdit != null ? loadingCredTokenEdit.getText().toString().trim() : "";
        CredentialPromptResult result;
        if (loadingCredDevMode) {
            if (appKey.isEmpty()) {
                showCredentialError("Ingresa el App Key de DEV.");
                return;
            }
            result = new CredentialPromptResult(DropboxDataDownloader.devCredentials(appKey), true, false, false);
        } else {
            boolean allEmpty = appKey.isEmpty() && secret.isEmpty() && token.isEmpty();
            if (allEmpty) {
                result = new CredentialPromptResult(null, false, true, false);
            } else if (appKey.isEmpty() || secret.isEmpty() || token.isEmpty()) {
                showCredentialError("Completa App Key, Secret y Code.");
                return;
            } else {
                result = new CredentialPromptResult(
                    new DropboxDataDownloader.Credentials(appKey, secret, token), false, false, false);
            }
        }
        hideCredentialModal();
        loadingCancelBtn.setVisibility(View.VISIBLE);
        synchronized (loadingCredLock) {
            loadingCredResult = result;
            loadingCredResultReady = true;
            loadingCredWaiting = false;
            loadingCredLock.notifyAll();
        }
    }

    private void cancelCredentialPromptFromUi() {
        hideCredentialModal();
        if (loadingStatusText != null) loadingStatusText.setText("LOADING...");
        if (loadingCancelBtn != null) loadingCancelBtn.setVisibility(View.VISIBLE);
        synchronized (loadingCredLock) {
            loadingCredCancelled = true;
            loadingCredResultReady = true;
            loadingCredWaiting = false;
            loadingCredLock.notifyAll();
        }
    }

    private CredentialPromptResult promptForCredentialsBlocking(String zone, String title, String error) {
        synchronized (loadingCredLock) {
            if (isFinishing() || isDestroyed()) return CredentialPromptResult.cancelled();
            loadingCredWaiting = true;
            loadingCredResultReady = false;
            loadingCredCancelled = false;
            loadingCredResult = null;
        }
        uiHandler.post(() -> {
            synchronized (loadingCredLock) {
                if (!loadingCredWaiting || loadingCredCancelled) return;
            }
            showCredentialModal(zone, title, error);
        });
        synchronized (loadingCredLock) {
            while (!loadingCredResultReady && !loadingCredCancelled) {
                try {
                    loadingCredLock.wait();
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    loadingCredCancelled = true;
                    break;
                }
            }
            if (loadingCredCancelled) return CredentialPromptResult.cancelled();
            return loadingCredResult != null ? loadingCredResult : new CredentialPromptResult(null, false, true, false);
        }
    }

    private boolean syncMapAssets(String zone, String slug, String title,
                                  DropboxDataDownloader.Listener listener) throws Exception {
        File root = new File(BO1_DATA_ROOT);
        DropboxDataDownloader.Credentials saved = loadSavedDropboxCredentials();
        String error = null;
        while (true) {
            CredentialPromptResult input = null;
            if (saved == null && !DropboxDataDownloader.hasAllLocalManifestFiles(getAssets(), root, zone)) {
                input = promptForCredentialsBlocking(zone, title, error);
                if (input.cancelled) return false;
                if (input.emptyAccept) {
                    error = "Siguen faltando archivos. Comprueba la carpeta y vuelve a aceptar.";
                    continue;
                }
                saved = input.credentials;
            }
            dataDownloader.setCredentials(saved);
            try {
                if (input != null && !DropboxDataDownloader.hasAllLocalManifestFiles(getAssets(), root, zone)) {
                    DropboxDataDownloader.Credentials verified = dataDownloader.authenticate(!input.devMode);
                    saveDropboxCredentials(new CredentialPromptResult(verified, input.devMode, false, false));
                }
                return dataDownloader.verifyAndSyncFromManifestBlocking(getAssets(), zone, slug, listener);
            } catch (Exception ex) {
                if (!DropboxDataDownloader.isAuthError(ex)) throw ex;
                clearSavedDropboxCredentials();
                saved = null;
                error = "Dropbox no pudo validar las credenciales. Comprueba los datos y el acceso a /data.";
            }
        }
    }

    private DropboxDataDownloader.Credentials loadSavedDropboxCredentials() {
        SharedPreferences prefs = getSharedPreferences("bo1_android_prefs", MODE_PRIVATE);
        String appKey = prefs.getString(CRED_PREF_APP_KEY, "").trim();
        if (appKey.isEmpty()) return null;
        String mode = prefs.getString(CRED_PREF_MODE, "");
        if ("dev".equals(mode)) {
            return DropboxDataDownloader.devCredentials(appKey);
        }
        String secret = prefs.getString(CRED_PREF_APP_SECRET, "").trim();
        String token = prefs.getString(CRED_PREF_REFRESH_TOKEN, "").trim();
        if (secret.isEmpty() || token.isEmpty()) return null;
        return new DropboxDataDownloader.Credentials(appKey, secret, token);
    }

    private void saveDropboxCredentials(CredentialPromptResult result) {
        if (result == null || result.credentials == null) return;
        SharedPreferences.Editor ed = getSharedPreferences("bo1_android_prefs", MODE_PRIVATE).edit();
        ed.putString(CRED_PREF_APP_KEY, result.credentials.appKey);
        if (result.devMode) {
            ed.putString(CRED_PREF_MODE, "dev");
            ed.remove(CRED_PREF_APP_SECRET);
            ed.remove(CRED_PREF_REFRESH_TOKEN);
        } else {
            ed.putString(CRED_PREF_MODE, "user");
            ed.putString(CRED_PREF_APP_SECRET, result.credentials.appSecret);
            ed.putString(CRED_PREF_REFRESH_TOKEN, result.credentials.refreshToken);
        }
        ed.apply();
        Log.i(TAG, "[DROPBOX-CRED] Credenciales guardadas (mode=" + (result.devMode ? "dev" : "user") + ")");
    }

    private void clearSavedDropboxCredentials() {
        getSharedPreferences("bo1_android_prefs", MODE_PRIVATE).edit()
            .remove(CRED_PREF_APP_KEY)
            .remove(CRED_PREF_APP_SECRET)
            .remove(CRED_PREF_REFRESH_TOKEN)
            .remove(CRED_PREF_MODE)
            .apply();
        Log.w(TAG, "[DROPBOX-CRED] Credenciales guardadas eliminadas tras rechazo de Dropbox");
    }

    private final Runnable loadingDotsRunnable = new Runnable() {
        @Override
        public void run() {
            if (!loadingScreenVisible || loadingReadyToContinue || loadingStatusText == null) return;
            if (!loadingDownloading) {
                loadingDotTick = (loadingDotTick + 1) & 3;
                String dots = (loadingDotTick == 1) ? "." : (loadingDotTick == 2) ? ".." : (loadingDotTick == 3) ? "..." : "";
                loadingStatusText.setText("LOADING" + dots);
            }
            uiHandler.postDelayed(this, 450);
        }
    };

    private void startLoadingVideoPlayback(String videoPath) {
        releaseLoadingVideoPlayer();
        if (videoPath == null || loadingVideoSurface == null) return;
        File f = new File(videoPath);
        if (!f.exists() || f.length() == 0) return;
        try {
            MediaPlayer mp = new MediaPlayer();
            mp.setDataSource(videoPath);
            mp.setSurface(loadingVideoSurface);
            mp.setLooping(false);
            mp.setVolume(isAudioMuted ? 0f : 1f, isAudioMuted ? 0f : 1f);
            mp.setOnPreparedListener(player -> {
                if (loadingScreenVisible) {
                    player.start();
                    Log.i(TAG, "[LOADSCREEN] Playing authentic BO1 loading video: " + videoPath
                        + " (" + player.getVideoWidth() + "x" + player.getVideoHeight()
                        + ", dur=" + player.getDuration() + "ms)");
                }
            });
            mp.setOnCompletionListener(player -> {
                Log.i(TAG, "[LOADSCREEN] Loading video finished (ready=" + loadingReadyToContinue + ")");
            });
            mp.setOnErrorListener((player, what, extra) -> {
                Log.w(TAG, "[LOADSCREEN] MediaPlayer error what=" + what + " extra=" + extra + " for " + videoPath);
                return true;
            });
            mp.prepareAsync();
            loadingMediaPlayer = mp;
        } catch (Exception e) {
            Log.w(TAG, "[LOADSCREEN] Failed to start loading video: " + e.getMessage());
        }
    }

    private void releaseLoadingVideoPlayer() {
        if (loadingMediaPlayer != null) {
            try {
                if (loadingMediaPlayer.isPlaying()) loadingMediaPlayer.stop();
            } catch (Exception ignored) {}
            try {
                loadingMediaPlayer.release();
            } catch (Exception ignored) {}
            loadingMediaPlayer = null;
        }
    }

    private void showLoadingScreen(String zone, String title) {
        loadingScreenVisible = true;
        loadingReadyToContinue = false;
        loadingDotTick = 0;
        if (loadingPulseAnim != null) {
            loadingPulseAnim.cancel();
            loadingPulseAnim = null;
        }
        if (loadingMapTitleText != null) {
            loadingMapTitleText.setText(title != null ? title.toUpperCase(Locale.US) : zone.toUpperCase(Locale.US));
        }
        if (loadingStatusText != null) {
            loadingStatusText.setAlpha(1f);
            loadingStatusText.setTextColor(0xFFD8DEE9);
            loadingStatusText.setText("LOADING...");
        }
        // Load static loadscreen art immediately as seamless backdrop
        if (loadingBgArtView != null) {
            File art = new File(BO1_DATA_ROOT + "/vel.gg/bsz/art/loadscreen_" + zone + ".webp");
            if (art.exists()) {
                Bitmap bmp = BitmapFactory.decodeFile(art.getAbsolutePath());
                loadingBgArtView.setImageBitmap(bmp);
            } else {
                loadingBgArtView.setImageDrawable(null);
            }
        }
        // Prefer standard VP9/Opus .webm (hardware decoded on Adreno 619), fallback to .av1.webm
        File webm = new File(BO1_DATA_ROOT + "/game/web/video/" + zone + "_load.webm");
        File av1  = new File(BO1_DATA_ROOT + "/game/web/video/" + zone + "_load.av1.webm");
        pendingLoadingVideoPath = webm.exists() ? webm.getAbsolutePath()
                                : (av1.exists() ? av1.getAbsolutePath() : null);

        if (menuWebView != null) menuWebView.setVisibility(View.GONE);
        if (hudOverlay != null) hudOverlay.setVisibility(View.GONE);
        if (loadingDlPanel != null) loadingDlPanel.setVisibility(View.GONE);
        if (loadingCancelBtn != null) loadingCancelBtn.setVisibility(View.GONE);
        hideCredentialModal();
        loadingDownloading = false;
        if (loadingOverlay != null) loadingOverlay.setVisibility(View.VISIBLE);

        if (loadingVideoSurface != null && pendingLoadingVideoPath != null) {
            startLoadingVideoPlayback(pendingLoadingVideoPath);
        }
        uiHandler.removeCallbacks(loadingDotsRunnable);
        uiHandler.postDelayed(loadingDotsRunnable, 450);
    }

    private void markLoadingScreenReady() {
        if (!loadingScreenVisible) return;
        loadingReadyToContinue = true;
        uiHandler.removeCallbacks(loadingDotsRunnable);
        if (loadingStatusText != null) {
            String prompt = nativeGetBo1Localize("PLATFORM_PRESS_TO_SKIP", "");
            if (prompt == null || prompt.isEmpty() || prompt.contains("&&") || prompt.contains("[{")) {
                prompt = "TAP SCREEN TO CONTINUE";
            }
            loadingStatusText.setTextColor(0xFFFFE082);
            loadingStatusText.setText(prompt.toUpperCase(Locale.US));
            loadingPulseAnim = ObjectAnimator.ofFloat(loadingStatusText, "alpha", 1.0f, 0.35f);
            loadingPulseAnim.setDuration(750);
            loadingPulseAnim.setRepeatMode(ValueAnimator.REVERSE);
            loadingPulseAnim.setRepeatCount(ValueAnimator.INFINITE);
            loadingPulseAnim.start();
        }
        Log.i(TAG, "[LOADSCREEN] Map loaded! Waiting for user tap to continue (story video keeps playing).");
    }

    private void enterGameAfterLoadingScreen() {
        loadingScreenVisible = false;
        loadingReadyToContinue = false;
        pendingLoadingVideoPath = null;
        uiHandler.removeCallbacks(loadingDotsRunnable);
        if (loadingPulseAnim != null) {
            loadingPulseAnim.cancel();
            loadingPulseAnim = null;
        }
        releaseLoadingVideoPlayer();
        if (loadingOverlay != null) loadingOverlay.setVisibility(View.GONE);

        inGame = true;
        adsToggle = padSprint = gamepadFireHeld = gamepadAdsHeld = false;
        resetHudTouches();
        isPaused = false;
        isNoclip = false;
        crouchToggle = proneToggle = false;
        updateStanceButtonsUi();
        updateMovementModeUi();
        if (pauseOverlay != null) pauseOverlay.setVisibility(View.GONE);
        if (gameOverOverlay != null) gameOverOverlay.setVisibility(View.GONE);
        if (hudOverlay != null) hudOverlay.setVisibility(View.VISIBLE);
        loadAuthenticBo1UiAssets();
        applyHudOpacity();
        if (isThirdPerson) {
            // Sync persisted 3rd-person preference into native runtime
            if (!nativeToggleThirdPerson()) nativeToggleThirdPerson();
        }
        nativeSetPaused(false);
        nativeSetAudioMuted(isAudioMuted);
        updateHudFromNative();
        Log.i(TAG, "[LOADSCREEN] User continued -> unpaused real BO1 server & audio.");
    }

    private void showMainMenu() {
        inGame = false;
        isPaused = false;
        loadingScreenVisible = false;
        loadingReadyToContinue = false;
        pendingLoadingVideoPath = null;
        uiHandler.removeCallbacks(loadingDotsRunnable);
        if (loadingPulseAnim != null) {
            loadingPulseAnim.cancel();
            loadingPulseAnim = null;
        }
        releaseLoadingVideoPlayer();
        if (loadingOverlay != null) loadingOverlay.setVisibility(View.GONE);
        nativeSetPaused(true);
        hideCredentialModal();
        moveForward = moveRight = moveUp = 0f;
        pushMove();
        if (pauseOverlay != null) pauseOverlay.setVisibility(View.GONE);
        if (gameOverOverlay != null) gameOverOverlay.setVisibility(View.GONE);
        hudOverlay.setVisibility(View.GONE);
        if (loadingOverlay != null) loadingOverlay.setVisibility(View.GONE);
        loadingScreenVisible = false;
        loadingReadyToContinue = false;
        loadingDownloading = false;
        releaseLoadingVideoPlayer();
        menuWebView.setVisibility(View.VISIBLE);
        menuWebView.reload();
    }

    private void pushMove() {
        nativeSetMoveInput(moveForward, moveRight, moveUp);
    }

    private boolean handleGameTouch(MotionEvent ev) {
        if (!inGame) return false;
        final int action = ev.getActionMasked();
        final int idx = ev.getActionIndex();
        final int pid = ev.getPointerId(idx);
        final float halfW = surfaceView.getWidth() * 0.5f;

        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                float x = ev.getX(idx), y = ev.getY(idx);
                if (x < halfW && movePointerId == -1) {
                    movePointerId = pid;
                    moveStartX = x;
                    moveStartY = y;
                    stick.setX(x - stick.getLayoutParams().width / 2f);
                    stick.setY(y - stick.getLayoutParams().height / 2f);
                    stick.setVisibility(View.VISIBLE);
                } else if (x >= halfW && lookPointerId == -1) {
                    lookPointerId = pid;
                    lookLastX = x;
                    lookLastY = y;
                }
                break;
            }
            case MotionEvent.ACTION_MOVE: {
                for (int i = 0; i < ev.getPointerCount(); ++i) {
                    int id = ev.getPointerId(i);
                    float x = ev.getX(i), y = ev.getY(i);
                    if (id == movePointerId) {
                        float dx = (x - moveStartX) / 140f;
                        float dy = (moveStartY - y) / 140f;
                        float distance = (float)Math.hypot(dx, dy);
                        boolean sprint = autoSprint && !isNoclip && distance >= 0.95f;
                        if (stickSprint != sprint) {
                            stickSprint = sprint;
                            syncSprint();
                        }
                        float scale = 140f / Math.max(1f, distance);
                        stick.setX(moveStartX + dx * scale - stick.getLayoutParams().width / 2f);
                        stick.setY(moveStartY - dy * scale - stick.getLayoutParams().height / 2f);
                        moveRight = Math.max(-1f, Math.min(1f, dx));
                        moveForward = Math.max(-1f, Math.min(1f, dy));
                        pushMove();
                    } else if (id == lookPointerId) {
                        float dx = x - lookLastX;
                        float dy = y - lookLastY;
                        lookLastX = x;
                        lookLastY = y;
                        // Grados BO1: yaw izquierda (+), pitch positivo = mirar abajo
                        dragCamera(dx, dy);
                    }
                }
                break;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL:
                resetHudTouches();
                pushMove();
                break;
            case MotionEvent.ACTION_POINTER_UP: {
                if (pid == movePointerId) {
                    stick.setVisibility(View.GONE);
                    movePointerId = -1;
                    stickSprint = false;
                    syncSprint();
                    moveForward = 0f;
                    moveRight = 0f;
                    pushMove();
                } else if (pid == lookPointerId) {
                    lookPointerId = -1;
                }
                break;
            }
        }
        return true;
    }

    private class Bo1Bridge {
        @JavascriptInterface
        public String getMapsJson() {
            StringBuilder sb = new StringBuilder("[");
            for (int i = 0; i < MAP_CATALOG.length; ++i) {
                String zone = MAP_CATALOG[i][0];
                String slug = MAP_CATALOG[i][1];
                String name = MAP_CATALOG[i][2];
                File ff = new File(BO1_DATA_ROOT + "/game/zone/Common/" + zone + ".ff");
                boolean exists = ff.exists() && ff.length() > 0;
                String mb = exists ? String.format(Locale.US, "%.1f", ff.length() / (1024.0 * 1024.0)) : "0";
                if (i > 0) sb.append(",");
                sb.append("{\"zone\":\"").append(zone)
                  .append("\",\"slug\":\"").append(slug)
                  .append("\",\"name\":\"").append(name)
                  .append("\",\"exists\":").append(exists)
                  .append(",\"sizeMB\":\"").append(mb).append("\"}");
            }
            sb.append("]");
            return sb.toString();
        }

        @JavascriptInterface
        public String getGpuInfo() {
            return nativeGetGpuInfo();
        }

        @JavascriptInterface
        public void launchMap(final String zone, final String slug, final String title) {
            if (!loadingMap.compareAndSet(false, true)) {
                Log.w(TAG, "Ignorando launchMap duplicado mientras ya se carga un mapa (" + zone + ")");
                return;
            }
            Log.i(TAG, "Lanzando mapa con descarga dinamica + pantalla de carga BO1: " + title + " (" + zone + ", slug=" + slug + ")");
            // Freeze server & mute in-game AAudio while downloading / playing loading video!
            nativeSetPaused(true);
            uiHandler.post(() -> {
                currentZone = zone;
                currentSlug = slug;
                currentTitle = title;
                showLoadingScreen(zone, title);
            });
            new Thread(() -> {
                String err = null;
                boolean cancelledByUser = false;
                try {
                    // Step 1: Dynamic per-map resumable sync from Dropbox (checks for missing or updated files)
                    if (dataDownloader == null) {
                        dataDownloader = new DropboxDataDownloader(new File(BO1_DATA_ROOT), null);
                    }
                    loadingDownloading = true;
                    uiHandler.post(() -> {
                        if (loadingStatusText != null) loadingStatusText.setText("CHECKING FILES...");
                        if (loadingCancelBtn != null) loadingCancelBtn.setVisibility(View.VISIBLE);
                    });

                    try {
                        boolean syncOk = syncMapAssets(zone, slug, title, new DropboxDataDownloader.Listener() {
                            @Override
                            public void onStatus(String message) {
                                uiHandler.post(() -> {
                                    if (loadingDlDetailText != null) {
                                        loadingDlDetailText.setTextColor(0xFFF2F5FA);
                                        loadingDlDetailText.setText(message);
                                    }
                                    if (loadingDlPanel != null) loadingDlPanel.setVisibility(View.VISIBLE);
                                });
                            }

                            @Override
                            public void onWarning(String warning) {
                                uiHandler.post(() -> {
                                    if (loadingDlDetailText != null) {
                                        loadingDlDetailText.setTextColor(0xFFFFD54F);
                                        loadingDlDetailText.setText(warning);
                                    }
                                    if (loadingDlPanel != null) loadingDlPanel.setVisibility(View.VISIBLE);
                                });
                            }

                            @Override
                            public void onProgress(int doneFiles, int totalFiles, long doneBytes, long totalBytes,
                                                   String currentFile, float speedMBps) {
                                uiHandler.post(() -> {
                                    if (loadingDlPanel != null) loadingDlPanel.setVisibility(View.VISIBLE);
                                    float frac = totalBytes > 0 ? Math.max(0f, Math.min(1f, (float) doneBytes / (float) totalBytes)) : 0f;
                                    if (loadingDlLineFill != null && loadingDlLineFill.getParent() instanceof View) {
                                        int trackW = ((View) loadingDlLineFill.getParent()).getWidth();
                                        if (trackW > 0) {
                                            ViewGroup.LayoutParams lp = loadingDlLineFill.getLayoutParams();
                                            lp.width = Math.round(trackW * frac);
                                            loadingDlLineFill.setLayoutParams(lp);
                                        }
                                    }
                                    double doneMb  = doneBytes  / (1024.0 * 1024.0);
                                    double totalMb = totalBytes / (1024.0 * 1024.0);
                                    String spd = speedMBps > 0.05f ? String.format(Locale.US, " · %.1f MB/s", speedMBps) : "";
                                    if (loadingStatusText != null) {
                                        loadingStatusText.setText(String.format(Locale.US, "DOWNLOADING %.0f%%", frac * 100f));
                                    }
                                    if (loadingDlDetailText != null) {
                                        loadingDlDetailText.setTextColor(0xFFF2F5FA);
                                        String shortName = (currentFile != null && currentFile.contains("/"))
                                                ? currentFile.substring(currentFile.lastIndexOf('/') + 1)
                                                : (currentFile != null ? currentFile : "");
                                        loadingDlDetailText.setText(String.format(Locale.US,
                                                "Descargando %s · %.1f / %.1f MB (%d/%d)%s",
                                                shortName, doneMb, totalMb, doneFiles, totalFiles, spd));
                                    }
                                });
                            }

                            @Override
                            public void onMediaAssetReady(String relativePath) {
                                // Immediately show authentic comic backdrop & start story video while .ff/.iwd finish!
                                uiHandler.post(() -> {
                                    if (!loadingScreenVisible) return;
                                    String low = relativePath.toLowerCase(Locale.US);
                                    if (low.endsWith(".webp") && loadingBgArtView != null) {
                                        File art = new File(BO1_DATA_ROOT, relativePath);
                                        if (art.exists()) {
                                            loadingBgArtView.setImageBitmap(BitmapFactory.decodeFile(art.getAbsolutePath()));
                                        }
                                    } else if (low.endsWith(".webm") && loadingMediaPlayer == null) {
                                        File vid = new File(BO1_DATA_ROOT, relativePath);
                                        if (vid.exists() && vid.length() > 0) {
                                            pendingLoadingVideoPath = vid.getAbsolutePath();
                                            if (loadingVideoSurface != null) {
                                                startLoadingVideoPlayback(pendingLoadingVideoPath);
                                            }
                                        }
                                    }
                                });
                            }

                            @Override
                            public void onComplete(int downloadedFiles, int skippedFiles, long totalBytes) {
                                uiHandler.post(() -> {
                                    if (loadingDlLineFill != null && loadingDlLineFill.getParent() instanceof View) {
                                        int trackW = ((View) loadingDlLineFill.getParent()).getWidth();
                                        if (trackW > 0) {
                                            ViewGroup.LayoutParams lp = loadingDlLineFill.getLayoutParams();
                                            lp.width = trackW;
                                            loadingDlLineFill.setLayoutParams(lp);
                                        }
                                    }
                                    if (loadingDlPanel != null) loadingDlPanel.setVisibility(View.GONE);
                                    if (loadingCancelBtn != null) loadingCancelBtn.setVisibility(View.GONE);
                                });
                            }

                            @Override
                            public void onPaused(long doneBytes, long totalBytes) {}

                            @Override
                            public void onError(String error) {}
                        });
                        if (!syncOk) {
                            cancelledByUser = true;
                        }
                    } catch (Exception syncEx) {
                        Log.w(TAG, "[DROPBOX-SYNC] Sync error: " + syncEx.getMessage());
                        File localMapFf = new File(BO1_DATA_ROOT + "/game/zone/Common/" + zone + ".ff");
                        if (!localMapFf.exists() || localMapFf.length() == 0) {
                            err = "Dropbox: " + (syncEx.getMessage() != null ? syncEx.getMessage() : "sin conexion");
                        } else {
                            // Offline play fallback when required map files already exist locally
                            Log.i(TAG, "[DROPBOX-SYNC] Offline fallback: local " + zone + ".ff exists, continuing load.");
                        }
                    }

                    loadingDownloading = false;
                    uiHandler.post(() -> {
                        if (loadingCancelBtn != null) loadingCancelBtn.setVisibility(View.GONE);
                        if (loadingStatusText != null) loadingStatusText.setText("LOADING...");
                        // Keep warning visible briefly if a manifest file was missing on Dropbox
                        boolean hasWarn = loadingDlDetailText != null
                                && loadingDlDetailText.getCurrentTextColor() == 0xFFFFD54F;
                        if (loadingDlPanel != null) {
                            if (hasWarn) {
                                uiHandler.postDelayed(() -> {
                                    if (loadingDlPanel != null && !loadingDownloading) {
                                        loadingDlPanel.setVisibility(View.GONE);
                                    }
                                }, 3000);
                            } else {
                                loadingDlPanel.setVisibility(View.GONE);
                            }
                        }
                    });

                    // Step 2: Load map into BO1 engine if sync succeeded (or offline fallback succeeded)
                    if (!cancelledByUser && err == null) {
                        String ffPath = BO1_DATA_ROOT + "/game/zone/Common/" + zone + ".ff";
                        err = nativeLoadMap(ffPath, zone, slug, BO1_DATA_ROOT);
                    }
                } finally {
                    loadingDownloading = false;
                    loadingMap.set(false);
                }

                final boolean wasCancelled = cancelledByUser;
                final String finalErr = err;
                final boolean ok = !wasCancelled && (finalErr == null || finalErr.isEmpty());
                uiHandler.post(() -> {
                    if (wasCancelled) {
                        showMainMenu();
                    } else if (ok) {
                        nativeSetPaused(true);
                        menuWebView.evaluateJavascript("window.onMapLoadFinished(true, '')", null);
                        markLoadingScreenReady();
                    } else {
                        showMainMenu();
                        String safeErr = finalErr.replace("'", "\\'").replace("\n", " ");
                        menuWebView.evaluateJavascript("window.onMapLoadFinished(false, '" + safeErr + "')", null);
                    }
                });
            }, "bo1-map-loader").start();
        }
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        nativeOnSurfaceCreated(holder.getSurface());
        final String gpu = nativeGetGpuInfo();
        uiHandler.post(() -> {
            if (menuWebView != null && gpu != null && !gpu.isEmpty()) {
                menuWebView.evaluateJavascript("window.onGpuReady('" + gpu.replace("'", "\\'") + "')", null);
            }
        });
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        nativeOnSurfaceChanged(width, height);
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        nativeOnSurfaceDestroyed();
    }

    @Override
    protected void onResume() {
        super.onResume();
        hideSystemUi();
        if (loadingScreenVisible && loadingMediaPlayer != null) {
            try { loadingMediaPlayer.start(); } catch (Exception ignored) {}
        }
        if (Build.VERSION.SDK_INT >= 30) {
            Log.i(TAG, "isExternalStorageManager=" + Environment.isExternalStorageManager());
        }
    }

    @Override
    protected void onPause() {
        if (inGame) resetHudTouches();
        super.onPause();
        if (loadingMediaPlayer != null) {
            try {
                if (loadingMediaPlayer.isPlaying()) loadingMediaPlayer.pause();
            } catch (Exception ignored) {}
        }
    }

    @Override
    protected void onDestroy() {
        uiHandler.removeCallbacks(hudTicker);
        uiHandler.removeCallbacks(gamepadLookTicker);
        uiHandler.removeCallbacks(loadingDotsRunnable);
        releaseLoadingVideoPlayer();
        hideCredentialModal();
        loadingCancelBtn.setVisibility(View.VISIBLE);
        synchronized (loadingCredLock) {
            loadingCredCancelled = true;
            loadingCredResultReady = true;
            loadingCredWaiting = false;
            loadingCredLock.notifyAll();
        }
        if (dataDownloader != null) dataDownloader.cancel();
        super.onDestroy();
    }

    // Authentic Bluetooth/USB Gamepad support (Xbox / PlayStation / Generic Android controllers)
    private static float applyDeadzone(float v, float dz) {
        if (Math.abs(v) < dz) return 0f;
        return (v > 0f ? (v - dz) : (v + dz)) / (1f - dz);
    }

    @Override
    public boolean onGenericMotionEvent(MotionEvent ev) {
        if ((ev.getSource() & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
            && ev.getAction() == MotionEvent.ACTION_MOVE && inGame && !isPaused) {
            float lx = applyDeadzone(ev.getAxisValue(MotionEvent.AXIS_X), 0.14f);
            float ly = applyDeadzone(ev.getAxisValue(MotionEvent.AXIS_Y), 0.14f);
            moveRight   = lx;
            moveForward = -ly;
            pushMove();

            float rx = ev.getAxisValue(MotionEvent.AXIS_Z);
            float ry = ev.getAxisValue(MotionEvent.AXIS_RZ);
            if (Math.abs(rx) < 0.01f && Math.abs(ry) < 0.01f) {
                rx = ev.getAxisValue(MotionEvent.AXIS_RX);
                ry = ev.getAxisValue(MotionEvent.AXIS_RY);
            }
            gamepadLookX = applyDeadzone(rx, 0.14f);
            gamepadLookY = applyDeadzone(ry, 0.14f);

            float rt = Math.max(ev.getAxisValue(MotionEvent.AXIS_RTRIGGER), ev.getAxisValue(MotionEvent.AXIS_GAS));
            float lt = Math.max(ev.getAxisValue(MotionEvent.AXIS_LTRIGGER), ev.getAxisValue(MotionEvent.AXIS_BRAKE));
            boolean fireNow = rt > 0.25f;
            boolean adsNow  = lt > 0.25f;
            if (fireNow != gamepadFireHeld) { gamepadFireHeld = fireNow; syncWeapons(); }
            if (adsNow  != gamepadAdsHeld)  { gamepadAdsHeld  = adsNow;  syncWeapons();  }
            return true;
        }
        return super.onGenericMotionEvent(ev);
    }

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        if (loadingScreenVisible) {
            if (loadingReadyToContinue && event.getRepeatCount() == 0) {
                enterGameAfterLoadingScreen();
                return true;
            }
            return true;
        }
        if (controls != null && controls.editing() && keyCode != KeyEvent.KEYCODE_BACK)
            return super.onKeyDown(keyCode, event);
        if (inGame && event.getRepeatCount() == 0) {
            switch (keyCode) {
                case KeyEvent.KEYCODE_BUTTON_A:      nativeSetButton(0, true); return true; // Jump
                case KeyEvent.KEYCODE_BUTTON_B:      nativeSetButton(2, true); return true; // Crouch
                case KeyEvent.KEYCODE_BUTTON_X:      nativeSetButton(5, true); nativeSetButton(6, true); return true; // Use/Reload
                case KeyEvent.KEYCODE_BUTTON_Y:      nativeSwapWeapon(); return true;       // Swap Weapon
                case KeyEvent.KEYCODE_BUTTON_L1:     nativeSetButton(10, true); return true; // Tactical
                case KeyEvent.KEYCODE_BUTTON_R1:     nativeSetButton(9, true); return true;  // Frag
                case KeyEvent.KEYCODE_BUTTON_THUMBL: padSprint = true; syncSprint(); return true;  // Sprint
                case KeyEvent.KEYCODE_BUTTON_THUMBR: nativeSetButton(7, true); return true;  // Melee
                case KeyEvent.KEYCODE_BUTTON_START:  setPaused(!isPaused); return true;
                case KeyEvent.KEYCODE_BUTTON_SELECT:
                case KeyEvent.KEYCODE_TAB:
                    scoreboardToggle = true;
                    nativeSetButton(11, true);
                    return true;
            }
        }
        return super.onKeyDown(keyCode, event);
    }

    @Override
    public boolean onKeyUp(int keyCode, KeyEvent event) {
        if (inGame) {
            switch (keyCode) {
                case KeyEvent.KEYCODE_BUTTON_A:      nativeSetButton(0, false); return true;
                case KeyEvent.KEYCODE_BUTTON_B:      nativeSetButton(2, false); return true;
                case KeyEvent.KEYCODE_BUTTON_X:      nativeSetButton(5, false); nativeSetButton(6, false); return true;
                case KeyEvent.KEYCODE_BUTTON_L1:     nativeSetButton(10, false); return true;
                case KeyEvent.KEYCODE_BUTTON_R1:     nativeSetButton(9, false); return true;
                case KeyEvent.KEYCODE_BUTTON_THUMBL: padSprint = false; syncSprint(); return true;
                case KeyEvent.KEYCODE_BUTTON_THUMBR: nativeSetButton(7, false); return true;
                case KeyEvent.KEYCODE_BUTTON_SELECT:
                case KeyEvent.KEYCODE_TAB:
                    scoreboardToggle = false;
                    nativeSetButton(11, false);
                    return true;
            }
        }
        return super.onKeyUp(keyCode, event);
    }

    @Override
    public void onBackPressed() {
        if (controls != null && controls.editing()) {
            controls.done();
            return;
        }
        if (loadingCredModal != null && loadingCredModal.getVisibility() == View.VISIBLE) {
            cancelCredentialPromptFromUi();
            return;
        }
        if (loadingScreenVisible) {
            if (loadingReadyToContinue) {
                enterGameAfterLoadingScreen();
            } else if (loadingDownloading && dataDownloader != null) {
                dataDownloader.cancel();
            }
        } else if (inGame) {
            setPaused(!isPaused);
        } else {
            super.onBackPressed();
        }
    }

    private void loadPersistentSettings() {
        SharedPreferences prefs = getSharedPreferences("bo1_android_prefs", MODE_PRIVATE);
        sensLevel = prefs.getInt("sensLevel", 1);
        if (sensLevel == 0) lookSensitivity = 0.16f;
        else if (sensLevel == 2) lookSensitivity = 0.38f;
        else { sensLevel = 1; lookSensitivity = 0.25f; }
        isAudioMuted    = prefs.getBoolean("isAudioMuted", false);
        isThirdPerson   = prefs.getBoolean("isThirdPerson", false);
        autoSprint = prefs.getBoolean("autoSprint", false);
        aimFire = prefs.getBoolean("aimFire", false);
        hudOpacityLevel = prefs.getInt("hudOpacityLevel", 0);
        brightness = Math.max(-100, Math.min(100, prefs.getInt("screenBrightnessFilter", 0)));
    }

    private void savePersistentSettings() {
        getSharedPreferences("bo1_android_prefs", MODE_PRIVATE).edit()
            .putBoolean("autoSprint", autoSprint)
            .putBoolean("aimFire", aimFire)
            .putInt("sensLevel", sensLevel)
            .putBoolean("isAudioMuted", isAudioMuted)
            .putBoolean("isThirdPerson", isThirdPerson)
            .putInt("hudOpacityLevel", hudOpacityLevel)
            .putInt("screenBrightnessFilter", brightness)
            .apply();
    }

    private void applyHudOpacity() {
        float alpha = (hudOpacityLevel == 0) ? 1.0f : (hudOpacityLevel == 1 ? 0.75f : 0.48f);
        if (controls != null) controls.display(isNoclip, alpha);
        if (stick != null) stick.setAlpha(alpha);
        if (pauseHudAlphaBtn != null) {
            pauseHudAlphaBtn.setText(
                hudOpacityLevel == 0 ? "CONTROLS OPACITY: 100%"
                : (hudOpacityLevel == 1 ? "CONTROLS OPACITY: 75%" : "CONTROLS OPACITY: 50%"));
        }
    }

    private void hideSystemUi() {
        getWindow().getDecorView().setSystemUiVisibility(
            View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
            | View.SYSTEM_UI_FLAG_FULLSCREEN
            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
            | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
    }

    private void ensureAllFilesAccess() {
        if (Build.VERSION.SDK_INT >= 30) {
            if (!Environment.isExternalStorageManager() && !permissionRequested) {
                permissionRequested = true;
                try {
                    Intent intent = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
                    intent.setData(Uri.parse("package:" + getPackageName()));
                    startActivity(intent);
                } catch (Exception e) {
                    startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
                }
            }
        }
    }
}
