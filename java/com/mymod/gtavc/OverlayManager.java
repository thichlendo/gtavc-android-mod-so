package com.mymod.gtavc;

import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.speech.tts.TextToSpeech;
import android.text.InputType;
import android.util.TypedValue;
import android.view.ActionMode;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.Menu;
import android.view.MenuItem;
import android.view.MotionEvent;
import android.view.SearchEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.view.accessibility.AccessibilityEvent;
import android.widget.Button;
import android.widget.CompoundButton;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;

import java.util.Locale;

public class OverlayManager {

    // Native callbacks registered from src/overlay_jni.cpp via RegisterNatives
    public static native void nativeAddMoney(int amount);
    public static native void nativeSetGodMode(boolean enabled);
    public static native void nativeSetInfiniteAmmo(boolean enabled);
    public static native void nativeSetNeverWanted(boolean enabled);
    public static native void nativeClearWanted();
    public static native void nativeGiveAllWeapons();
    public static native void nativeSpawnVehicle(int modelId);
    public static native void nativeFixVehicle();
    public static native void nativeSetWeather(int weatherIndex);
    public static native void nativePassMission();
    public static native void nativeSetTimeScale(float scale);
    public static native void nativeSelectWeapon(int weaponId);
    public static native void nativeSetVehicleSpeedEnabled(boolean enabled);
    public static native void nativeSetVehicleSpeedMultiplier(float multiplier);
    public static native void nativeSetFlyingCarsEnabled(boolean enabled);
    public static native void nativeSetFlyingSpeedMultiplier(float multiplier);
    public static native void nativeSetNoVehicleScratch(boolean enabled);
    public static native void nativeSetPedModelId(int modelId);
    public static native void nativeSetSpecialCharacter(String modelName);
    public static native void nativeSetOutfit(String outfitName);
    public static native void nativeLogStep(String msg);

    private static void safeLog(String msg) {
        try {
            nativeLogStep(msg);
        } catch (Throwable ignored) {
        }
    }

    private static volatile OverlayManager sInstance;

    private final Activity mActivity;
    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private FrameLayout mRootOverlay;
    private TextView mSubtitleView;
    private View mMenuContainer;
    private WeaponWheelView mWheelView;
    private TextToSpeech mTts;
    private volatile boolean mTtsReady = false;

    private boolean mSubtitleEnabled = true;
    private boolean mTtsEnabled = true;
    private boolean mMenuVisible = false;
    private boolean mWheelActive = false;

    // 4-tap detection within 600ms
    private final long[] mTapTimes = new long[4];
    private int mTapCount = 0;
    private float mLastTapX = 0f;
    private float mLastTapY = 0f;

    // Weapon wheel long-press (>200ms) in top-right HUD region
    private boolean mPendingWheelHold = false;
    private float mHoldStartX = 0f;
    private float mHoldStartY = 0f;
    private final Runnable mHideSubtitleTask = new Runnable() {
        @Override
        public void run() {
            try {
                if (mSubtitleView != null) {
                    mSubtitleView.setVisibility(View.GONE);
                }
            } catch (Throwable ignored) {
            }
        }
    };

    private final Runnable mActivateWheelTask = new Runnable() {
        @Override
        public void run() {
            try {
                if (mPendingWheelHold && !mMenuVisible && mWheelView != null) {
                    mWheelActive = true;
                    mWheelView.resetSelection();
                    mWheelView.setVisibility(View.VISIBLE);
                    nativeSetTimeScale(0.25f);
                }
            } catch (Throwable t) {
                safeLog("activateWheel error: " + t);
            }
        }
    };

    private OverlayManager(Activity activity) {
        mActivity = activity;
    }

    private static boolean isActivityDead(Activity activity) {
        if (activity == null || activity.isFinishing()) return true;
        if (Build.VERSION.SDK_INT >= 17) {
            try {
                if (activity.isDestroyed()) return true;
            } catch (Throwable ignored) {
            }
        }
        return false;
    }

    public static void attach(final Activity activity) {
        try {
            if (isActivityDead(activity)) {
                safeLog("attach() skipped: activity null/finishing/destroyed");
                return;
            }
            safeLog("attach() posting initUi onto Activity.runOnUiThread (" + activity.getClass().getName() + ")");
            activity.runOnUiThread(new Runnable() {
                @Override
                public void run() {
                    try {
                        safeLog("runOnUiThread entered (thread=" + Thread.currentThread().getName() + ")");
                        if (isActivityDead(activity)) {
                            safeLog("runOnUiThread aborted: activity finishing/destroyed");
                            return;
                        }
                        if (sInstance != null && sInstance.mActivity == activity) {
                            safeLog("runOnUiThread skipped: already attached to this Activity");
                            return;
                        }
                        OverlayManager mgr = new OverlayManager(activity);
                        mgr.initUi();
                        sInstance = mgr;
                        safeLog("OverlayManager UI attached successfully on main thread");
                    } catch (Throwable t) {
                        safeLog("runOnUiThread initUi EXCEPTION: " + t);
                    }
                }
            });
        } catch (Throwable t) {
            safeLog("attach() EXCEPTION: " + t);
        }
    }

    public static void showSubtitle(final String text, final int durationMs) {
        try {
            final OverlayManager mgr = sInstance;
            if (mgr == null || text == null || text.isEmpty()) return;
            mgr.mHandler.post(new Runnable() {
                @Override
                public void run() {
                    try {
                        mgr.handleSubtitle(text, durationMs);
                    } catch (Throwable t) {
                        safeLog("handleSubtitle EXCEPTION: " + t);
                    }
                }
            });
        } catch (Throwable ignored) {
        }
    }

    private int dp(int value) {
        return (int) TypedValue.applyDimension(
                TypedValue.COMPLEX_UNIT_DIP, value, mActivity.getResources().getDisplayMetrics());
    }

    private void initUi() {
        Window window = mActivity.getWindow();
        if (window == null) {
            safeLog("initUi aborted: window is null");
            return;
        }
        View rawDecor = window.getDecorView();
        if (!(rawDecor instanceof ViewGroup)) {
            safeLog("initUi aborted: decorView is not ViewGroup");
            return;
        }
        ViewGroup decor = (ViewGroup) rawDecor;

        // 1. Transparent FrameLayout root (non-blocking when menu & wheel are hidden)
        mRootOverlay = new FrameLayout(mActivity);
        mRootOverlay.setClickable(false);
        mRootOverlay.setFocusable(false);
        decor.addView(mRootOverlay, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));

        // 2. Native Android Vietnamese Subtitle TextView anchored at bottom center
        mSubtitleView = new TextView(mActivity);
        mSubtitleView.setTextColor(Color.WHITE);
        mSubtitleView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 18f);
        mSubtitleView.setTypeface(Typeface.DEFAULT_BOLD);
        mSubtitleView.setGravity(Gravity.CENTER);
        mSubtitleView.setShadowLayer(4f, 2f, 2f, Color.BLACK);
        mSubtitleView.setPadding(dp(16), dp(8), dp(16), dp(8));
        GradientDrawable subBg = new GradientDrawable();
        subBg.setColor(0x99000000);
        subBg.setCornerRadius(dp(10));
        mSubtitleView.setBackground(subBg);
        mSubtitleView.setVisibility(View.GONE);
        mSubtitleView.setClickable(false);

        FrameLayout.LayoutParams subLp = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        subLp.bottomMargin = dp(26);
        subLp.leftMargin = dp(24);
        subLp.rightMargin = dp(24);
        mRootOverlay.addView(mSubtitleView, subLp);

        // 3. GTA V Weapon Wheel overlay (centered, hidden by default)
        mWheelView = new WeaponWheelView(mActivity);
        mWheelView.setVisibility(View.GONE);
        mRootOverlay.addView(mWheelView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));

        // 4. Mod Menu container (hidden by default)
        mMenuContainer = buildModMenu();
        mMenuContainer.setVisibility(View.GONE);
        mRootOverlay.addView(mMenuContainer, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT));

        // 5. Defer Vietnamese TextToSpeech initialization safely on the Android Main Thread
        mHandler.postDelayed(new Runnable() {
            @Override
            public void run() {
                initTextToSpeechOnUiThread();
            }
        }, 1500);

        // 6. Install non-blocking Window.Callback observer for 4-tap & weapon wheel
        try {
            final Window.Callback origCallback = window.getCallback();
            if (origCallback != null) {
                window.setCallback(new TouchObserverCallback(origCallback));
            }
        } catch (Throwable t) {
            safeLog("setCallback EXCEPTION: " + t);
        }

        handleSubtitle("MyMod GTA:VC đã sẵn sàng! Chạm nhanh 4 lần để mở Menu Mod.", 4500);
    }

    private void initTextToSpeechOnUiThread() {
        try {
            if (isActivityDead(mActivity)) return;
            Context appCtx = mActivity.getApplicationContext();
            if (appCtx == null) appCtx = mActivity;
            safeLog("Initializing TextToSpeech on main thread...");
            mTts = new TextToSpeech(appCtx, new TextToSpeech.OnInitListener() {
                @Override
                public void onInit(int status) {
                    try {
                        if (status == TextToSpeech.SUCCESS && mTts != null) {
                            int res = mTts.setLanguage(new Locale("vi", "VN"));
                            mTtsReady = (res != TextToSpeech.LANG_MISSING_DATA &&
                                         res != TextToSpeech.LANG_NOT_SUPPORTED);
                            mTts.setSpeechRate(1.05f);
                            safeLog("TextToSpeech onInit SUCCESS (vi-VN ready=" + mTtsReady + ", res=" + res + ")");
                        } else {
                            mTtsReady = false;
                            safeLog("TextToSpeech onInit status=" + status);
                        }
                    } catch (Throwable t) {
                        mTtsReady = false;
                        safeLog("TextToSpeech onInit EXCEPTION: " + t);
                    }
                }
            });
        } catch (Throwable t) {
            mTtsReady = false;
            mTts = null;
            safeLog("TextToSpeech constructor EXCEPTION: " + t);
        }
    }

    private void handleSubtitle(String text, int durationMs) {
        try {
            if (mSubtitleEnabled && mSubtitleView != null) {
                mSubtitleView.setText(text);
                mSubtitleView.setVisibility(View.VISIBLE);
                mHandler.removeCallbacks(mHideSubtitleTask);
                mHandler.postDelayed(mHideSubtitleTask, Math.max(2000, durationMs));
            }
            if (mTtsEnabled && mTtsReady && mTts != null) {
                try {
                    mTts.speak(text, TextToSpeech.QUEUE_FLUSH, null, "gtavc_sub");
                } catch (Throwable t) {
                    safeLog("TextToSpeech speak EXCEPTION: " + t);
                }
            }
        } catch (Throwable t) {
            safeLog("handleSubtitle inner EXCEPTION: " + t);
        }
    }

    private void toggleMenu() {
        try {
            mMenuVisible = !mMenuVisible;
            if (mMenuContainer != null) {
                mMenuContainer.setVisibility(mMenuVisible ? View.VISIBLE : View.GONE);
            }
        } catch (Throwable t) {
            safeLog("toggleMenu EXCEPTION: " + t);
        }
    }

    private View buildModMenu() {
        // Dimmed backdrop that closes menu only via close button (blocks game touches while open)
        FrameLayout backdrop = new FrameLayout(mActivity);
        backdrop.setBackgroundColor(0x88000000);
        backdrop.setClickable(true);

        LinearLayout card = new LinearLayout(mActivity);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(16), dp(14), dp(16), dp(14));
        GradientDrawable cardBg = new GradientDrawable();
        cardBg.setColor(0xEE161822);
        cardBg.setCornerRadius(dp(14));
        cardBg.setStroke(dp(2), 0xFFFF4081);
        card.setBackground(cardBg);

        // Header bar
        LinearLayout header = new LinearLayout(mActivity);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);

        TextView title = new TextView(mActivity);
        title.setText("MENU MOD GTA: VICE CITY");
        title.setTextColor(0xFFFF80AB);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 17f);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        LinearLayout.LayoutParams titleLp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        header.addView(title, titleLp);

        Button closeBtn = createStyledButton("ĐÓNG ✕", 0xFFD81B60);
        closeBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                toggleMenu();
            }
        });
        header.addView(closeBtn);
        card.addView(header);

        // Scrollable content
        ScrollView scroll = new ScrollView(mActivity);
        LinearLayout body = new LinearLayout(mActivity);
        body.setOrientation(LinearLayout.VERTICAL);
        body.setPadding(0, dp(10), 0, dp(6));
        scroll.addView(body);

        // --- Section 1: Tiền (Money) ---
        body.addView(createSectionHeader("TIỀN TỆ"));
        LinearLayout moneyRow = new LinearLayout(mActivity);
        moneyRow.setOrientation(LinearLayout.HORIZONTAL);
        moneyRow.setGravity(Gravity.CENTER_VERTICAL);

        final EditText moneyInput = new EditText(mActivity);
        moneyInput.setHint("Nhập số tiền...");
        moneyInput.setHintTextColor(0xFF9999AA);
        moneyInput.setTextColor(Color.WHITE);
        moneyInput.setInputType(InputType.TYPE_CLASS_NUMBER);
        moneyInput.setSingleLine(true);
        GradientDrawable inputBg = new GradientDrawable();
        inputBg.setColor(0xFF23263A);
        inputBg.setCornerRadius(dp(8));
        moneyInput.setBackground(inputBg);
        moneyInput.setPadding(dp(10), dp(8), dp(10), dp(8));
        LinearLayout.LayoutParams inputLp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        inputLp.rightMargin = dp(8);
        moneyRow.addView(moneyInput, inputLp);

        Button addCustomBtn = createStyledButton("Cộng", 0xFF00897B);
        addCustomBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                try {
                    String txt = moneyInput.getText().toString().trim();
                    if (!txt.isEmpty()) {
                        int val = Integer.parseInt(txt);
                        nativeAddMoney(val);
                        Toast.makeText(mActivity, "Đã cộng +" + val + "$", Toast.LENGTH_SHORT).show();
                    }
                } catch (Throwable ignored) {
                }
            }
        });
        LinearLayout.LayoutParams btnSpace = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        btnSpace.rightMargin = dp(6);
        moneyRow.addView(addCustomBtn, btnSpace);

        Button add10kBtn = createStyledButton("+10.000$", 0xFF2E7D32);
        add10kBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                try {
                    nativeAddMoney(10000);
                    Toast.makeText(mActivity, "Đã cộng +10.000$", Toast.LENGTH_SHORT).show();
                } catch (Throwable ignored) {
                }
            }
        });
        moneyRow.addView(add10kBtn);
        body.addView(moneyRow);

        // --- Section 2: Công tắc chiến đấu & phụ đề ---
        body.addView(createSectionHeader("TÍNH NĂNG & PHỤ ĐỀ"));

        body.addView(createSwitchRow("Bất tử (Nhân vật & Xe đang lái)", false,
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean isChecked) {
                        try {
                            nativeSetGodMode(isChecked);
                        } catch (Throwable ignored) {
                        }
                    }
                }));

        body.addView(createSwitchRow("Vô hạn đạn", false,
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean isChecked) {
                        try {
                            nativeSetInfiniteAmmo(isChecked);
                        } catch (Throwable ignored) {
                        }
                    }
                }));

        body.addView(createSwitchRow("Không bị cảnh sát truy nã (Never Wanted)", false,
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean isChecked) {
                        try {
                            nativeSetNeverWanted(isChecked);
                        } catch (Throwable ignored) {
                        }
                    }
                }));

        body.addView(createSwitchRow("Phụ đề nổi Android (Tiếng Việt)", mSubtitleEnabled,
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean isChecked) {
                        try {
                            mSubtitleEnabled = isChecked;
                            if (!isChecked && mSubtitleView != null) {
                                mSubtitleView.setVisibility(View.GONE);
                            }
                        } catch (Throwable ignored) {
                        }
                    }
                }));

        body.addView(createSwitchRow("Lồng tiếng Việt tự động (TTS)", mTtsEnabled,
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean isChecked) {
                        try {
                            mTtsEnabled = isChecked;
                            if (!isChecked && mTts != null) {
                                mTts.stop();
                            }
                        } catch (Throwable ignored) {
                        }
                    }
                }));

        // --- Section 3: Vũ khí & Nhiệm vụ ---
        body.addView(createSectionHeader("VŨ KHÍ & NHIỆM VỤ"));
        LinearLayout actionRow = new LinearLayout(mActivity);
        actionRow.setOrientation(LinearLayout.HORIZONTAL);

        Button allWeaponsBtn = createStyledButton("Cấp tất cả súng", 0xFF1E88E5);
        allWeaponsBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                try {
                    nativeGiveAllWeapons();
                    Toast.makeText(mActivity, "Đã cấp đầy đủ vũ khí!", Toast.LENGTH_SHORT).show();
                } catch (Throwable ignored) {
                }
            }
        });
        LinearLayout.LayoutParams halfLp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        halfLp.rightMargin = dp(8);
        actionRow.addView(allWeaponsBtn, halfLp);

        Button passMissionBtn = createStyledButton("Hoàn thành nhanh nhiệm vụ", 0xFFF4511E);
        passMissionBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                try {
                    nativePassMission();
                } catch (Throwable ignored) {
                }
            }
        });
        LinearLayout.LayoutParams halfLp2 = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        actionRow.addView(passMissionBtn, halfLp2);
        body.addView(actionRow);

        // --- Section 3b: Truy nã, Sửa xe & Thời tiết ---
        body.addView(createSectionHeader("TRUY NÃ, SỬA XE & THỜI TIẾT"));
        LinearLayout utilRow1 = new LinearLayout(mActivity);
        utilRow1.setOrientation(LinearLayout.HORIZONTAL);

        Button clearWantedBtn = createStyledButton("Xóa sao truy nã", 0xFF0288D1);
        clearWantedBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                try {
                    nativeClearWanted();
                    Toast.makeText(mActivity, "Đã xóa toàn bộ sao truy nã!", Toast.LENGTH_SHORT).show();
                } catch (Throwable ignored) {
                }
            }
        });
        LinearLayout.LayoutParams utilLp1 = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        utilLp1.rightMargin = dp(8);
        utilRow1.addView(clearWantedBtn, utilLp1);

        Button fixCarBtn = createStyledButton("Sửa xe đang lái", 0xFF00897B);
        fixCarBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                try {
                    nativeFixVehicle();
                    Toast.makeText(mActivity, "Đã sửa xe đang lái!", Toast.LENGTH_SHORT).show();
                } catch (Throwable ignored) {
                }
            }
        });
        LinearLayout.LayoutParams utilLp2 = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        utilRow1.addView(fixCarBtn, utilLp2);
        body.addView(utilRow1);

        LinearLayout weatherRow = new LinearLayout(mActivity);
        weatherRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams wRowLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        wRowLp.topMargin = dp(6);
        weatherRow.setLayoutParams(wRowLp);

        final String[] weatherNames = {"Trời nắng", "Trời mưa", "Sương mù", "Nhiều mây"};
        final int[] weatherColors = {0xFFEF6C00, 0xFF3949AB, 0xFF546E7A, 0xFF455A64};
        for (int wi = 0; wi < weatherNames.length; ++wi) {
            final int wIdx = wi;
            Button wBtn = createStyledButton(weatherNames[wi], weatherColors[wi]);
            wBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
            wBtn.setOnClickListener(new View.OnClickListener() {
                @Override
                public void onClick(View v) {
                    try {
                        nativeSetWeather(wIdx);
                        Toast.makeText(mActivity, "Thời tiết: " + weatherNames[wIdx], Toast.LENGTH_SHORT).show();
                    } catch (Throwable ignored) {
                    }
                }
            });
            LinearLayout.LayoutParams wLp = new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (wi + 1 < weatherNames.length) wLp.rightMargin = dp(4);
            weatherRow.addView(wBtn, wLp);
        }
        body.addView(weatherRow);

        // --- Section 3c: Tùy chỉnh Xe cộ (Tốc độ, Xe bay, Chống trầy xước) ---
        body.addView(createSectionHeader("XE CỘ: TỐC ĐỘ, XE BAY & CHỐNG TRẦY"));
        buildVehicleModsSection(body);

        // --- Section 3d: Nhân vật & Trang phục ---
        body.addView(createSectionHeader("NHÂN VẬT & TRANG PHỤC"));
        buildCharacterAndOutfitSection(body);

        // --- Section 4: Gọi xe phân nhóm đầy đủ ID 130 - 236 ---
        body.addView(createSectionHeader("GỌI XE ĐẦY ĐỦ (ID 130 – 236)"));
        buildVehicleSpawner(body);

        LinearLayout.LayoutParams scrollLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f);
        card.addView(scroll, scrollLp);

        int maxW = Math.min(dp(520), (int) (mActivity.getResources().getDisplayMetrics().widthPixels * 0.90f));
        int maxH = (int) (mActivity.getResources().getDisplayMetrics().heightPixels * 0.86f);
        FrameLayout.LayoutParams cardLp = new FrameLayout.LayoutParams(maxW, maxH, Gravity.CENTER);
        backdrop.addView(card, cardLp);
        return backdrop;
    }

    private TextView createSectionHeader(String text) {
        TextView tv = new TextView(mActivity);
        tv.setText(text);
        tv.setTextColor(0xFF80DEEA);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(12);
        lp.bottomMargin = dp(6);
        tv.setLayoutParams(lp);
        return tv;
    }

    private View createSwitchRow(String label, boolean initial, CompoundButton.OnCheckedChangeListener listener) {
        LinearLayout row = new LinearLayout(mActivity);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(dp(8), dp(6), dp(8), dp(6));

        TextView tv = new TextView(mActivity);
        tv.setText(label);
        tv.setTextColor(Color.WHITE);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f);
        row.addView(tv, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Switch sw = new Switch(mActivity);
        sw.setChecked(initial);
        sw.setOnCheckedChangeListener(listener);
        row.addView(sw);
        return row;
    }

    private Button createStyledButton(String text, int bgColor) {
        Button btn = new Button(mActivity);
        btn.setText(text);
        btn.setTextColor(Color.WHITE);
        btn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        btn.setAllCaps(false);
        btn.setPadding(dp(12), dp(6), dp(12), dp(6));
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(bgColor);
        bg.setCornerRadius(dp(8));
        btn.setBackground(bg);
        return btn;
    }

    private static class NamedSkinEntry {
        final String label;
        final String internalName;
        final int modelId; // >= 0 for numeric Ped Model ID, -1 for special model name
        NamedSkinEntry(String label, String internalName, int modelId) {
            this.label = label;
            this.internalName = internalName;
            this.modelId = modelId;
        }
    }

    // Verified GTA:VC v1.07 characters (special .rodata models + iconic numeric Ped IDs)
    private static final NamedSkinEntry[] CHARACTER_ENTRIES = new NamedSkinEntry[] {
        new NamedSkinEntry("Lance Vance", "igbuddy", -1),
        new NamedSkinEntry("Ricardo Diaz", "igdiaz", -1),
        new NamedSkinEntry("Ken Rosenberg", "igken", -1),
        new NamedSkinEntry("Sonny Forelli", "igsonny", -1),
        new NamedSkinEntry("Candy Suxxx", "igcandy", -1),
        new NamedSkinEntry("Phil Cassidy", "igphil", -1),
        new NamedSkinEntry("Mercedes Cortez", "igmerc", -1),
        new NamedSkinEntry("Hilary King", "ighlary", -1),
        new NamedSkinEntry("Jezz Torrent", "igjezz", -1),
        new NamedSkinEntry("Dick Tanner", "igdick", -1),
        new NamedSkinEntry("Cảnh sát (ID 1)", null, 1),
        new NamedSkinEntry("Đặc nhiệm SWAT (ID 2)", null, 2),
        new NamedSkinEntry("Đặc vụ FBI (ID 3)", null, 3),
        new NamedSkinEntry("Quân đội (ID 4)", null, 4),
        new NamedSkinEntry("Y tá cứu thương (ID 5)", null, 5),
        new NamedSkinEntry("Lính cứu hỏa (ID 6)", null, 6),
    };

    // Verified Tommy Vercetti outfits extracted directly from libGTAVC.so v1.07 .rodata (0x32d6e4..0x32d734)
    private static final NamedSkinEntry[] OUTFIT_ENTRIES = new NamedSkinEntry[] {
        new NamedSkinEntry("Mặc định đường phố (Hawaii)", "player", -1),
        new NamedSkinEntry("Tiệc tối Soiree (Vest tím)", "player2", -1),
        new NamedSkinEntry("Thợ máy / Công nhân", "player3", -1),
        new NamedSkinEntry("Câu lạc bộ Golf", "player4", -1),
        new NamedSkinEntry("Áo hoa băng Cuba (Havana)", "player5", -1),
        new NamedSkinEntry("Cảnh sát VCPD (Cop)", "player6", -1),
        new NamedSkinEntry("Đời thường (Casual)", "player7", -1),
        new NamedSkinEntry("Ông trùm (Mr. Vercetti)", "player8", -1),
        new NamedSkinEntry("Đồ thể thao Đen", "player9", -1),
        new NamedSkinEntry("Đồ thể thao Đỏ", "play10", -1),
        new NamedSkinEntry("Đồ cướp nhà băng", "play11", -1),
        new NamedSkinEntry("Áo thun Frankie (100%)", "play12", -1),
    };

    private void buildVehicleModsSection(LinearLayout parent) {
        // 1. Vehicle Speed toggle + slider (0.5x - 5.0x) + Reset 1.0x
        parent.addView(createSwitchRow("Bật chỉnh tốc độ xe", false,
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean isChecked) {
                        try {
                            nativeSetVehicleSpeedEnabled(isChecked);
                        } catch (Throwable ignored) {
                        }
                    }
                }));

        parent.addView(createMultiplierSliderRow("Tốc độ xe", 1.0f, new MultiplierChangeListener() {
            @Override
            public void onChanged(float value) {
                try {
                    nativeSetVehicleSpeedMultiplier(value);
                } catch (Throwable ignored) {
                }
            }
        }));

        // 2. Flying Cars toggle + Flying Speed slider (0.5x - 5.0x) + Reset 1.0x
        parent.addView(createSwitchRow("Xe bay (Ô tô & Xe máy)", false,
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean isChecked) {
                        try {
                            nativeSetFlyingCarsEnabled(isChecked);
                            Toast.makeText(mActivity,
                                    isChecked ? "Đã bật Xe bay! Tăng tốc + kéo lùi/phanh tay để cất cánh"
                                              : "Đã tắt Xe bay",
                                    Toast.LENGTH_SHORT).show();
                        } catch (Throwable ignored) {
                        }
                    }
                }));

        parent.addView(createMultiplierSliderRow("Tốc độ bay", 1.0f, new MultiplierChangeListener() {
            @Override
            public void onChanged(float value) {
                try {
                    nativeSetFlyingSpeedMultiplier(value);
                } catch (Throwable ignored) {
                }
            }
        }));

        // 3. No Vehicle Scratch / No Dent toggle
        parent.addView(createSwitchRow("Xe không bị trầy xước / móp méo", false,
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean isChecked) {
                        try {
                            nativeSetNoVehicleScratch(isChecked);
                        } catch (Throwable ignored) {
                        }
                    }
                }));
    }

    private interface MultiplierChangeListener {
        void onChanged(float value);
    }

    private View createMultiplierSliderRow(
            final String labelPrefix,
            final float defaultValue,
            final MultiplierChangeListener listener) {
        LinearLayout box = new LinearLayout(mActivity);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(8), dp(4), dp(8), dp(6));

        LinearLayout topRow = new LinearLayout(mActivity);
        topRow.setOrientation(LinearLayout.HORIZONTAL);
        topRow.setGravity(Gravity.CENTER_VERTICAL);

        final TextView valueLabel = new TextView(mActivity);
        valueLabel.setText(String.format(Locale.US, "%s: %.1fx", labelPrefix, defaultValue));
        valueLabel.setTextColor(0xFFFFD54F);
        valueLabel.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        valueLabel.setTypeface(Typeface.DEFAULT_BOLD);
        topRow.addView(valueLabel, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        final SeekBar seek = new SeekBar(mActivity);
        seek.setMax(45); // 0..45 -> 0.5x..5.0x in 0.1x steps
        final int defaultProgress = Math.max(0, Math.min(45, Math.round((defaultValue - 0.5f) * 10f)));
        seek.setProgress(defaultProgress);

        Button resetBtn = createStyledButton("Reset 1.0x", 0xFF455A64);
        resetBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        resetBtn.setPadding(dp(8), dp(3), dp(8), dp(3));
        resetBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                seek.setProgress(defaultProgress);
                valueLabel.setText(String.format(Locale.US, "%s: %.1fx", labelPrefix, defaultValue));
                listener.onChanged(defaultValue);
            }
        });
        topRow.addView(resetBtn);
        box.addView(topRow);

        seek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                float val = 0.5f + (progress * 0.1f);
                valueLabel.setText(String.format(Locale.US, "%s: %.1fx", labelPrefix, val));
                if (fromUser) {
                    listener.onChanged(val);
                }
            }

            @Override
            public void onStartTrackingTouch(SeekBar seekBar) {
            }

            @Override
            public void onStopTrackingTouch(SeekBar seekBar) {
                float val = 0.5f + (seekBar.getProgress() * 0.1f);
                listener.onChanged(val);
            }
        });

        LinearLayout.LayoutParams seekLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        seekLp.topMargin = dp(2);
        box.addView(seek, seekLp);
        return box;
    }

    private void buildCharacterAndOutfitSection(LinearLayout parent) {
        // Restore default Tommy (ID 0) + Custom Ped Model ID input
        LinearLayout topControls = new LinearLayout(mActivity);
        topControls.setOrientation(LinearLayout.HORIZONTAL);
        topControls.setGravity(Gravity.CENTER_VERTICAL);

        Button resetTommyBtn = createStyledButton("Về Tommy (ID 0)", 0xFF00897B);
        resetTommyBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        resetTommyBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                try {
                    nativeSetPedModelId(0);
                    Toast.makeText(mActivity, "Đã khôi phục Tommy Vercetti (ID 0)", Toast.LENGTH_SHORT).show();
                } catch (Throwable ignored) {
                }
            }
        });
        LinearLayout.LayoutParams tommyLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        tommyLp.rightMargin = dp(6);
        topControls.addView(resetTommyBtn, tommyLp);

        final EditText pedIdInput = new EditText(mActivity);
        pedIdInput.setHint("Model ID (0-106)");
        pedIdInput.setHintTextColor(0xFF9999AA);
        pedIdInput.setTextColor(Color.WHITE);
        pedIdInput.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        pedIdInput.setInputType(InputType.TYPE_CLASS_NUMBER);
        pedIdInput.setSingleLine(true);
        GradientDrawable idBg = new GradientDrawable();
        idBg.setColor(0xFF23263A);
        idBg.setCornerRadius(dp(8));
        pedIdInput.setBackground(idBg);
        pedIdInput.setPadding(dp(8), dp(6), dp(8), dp(6));
        LinearLayout.LayoutParams idLp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        idLp.rightMargin = dp(6);
        topControls.addView(pedIdInput, idLp);

        Button applyIdBtn = createStyledButton("Đổi ID", 0xFF8E24AA);
        applyIdBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        applyIdBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                try {
                    String txt = pedIdInput.getText().toString().trim();
                    if (!txt.isEmpty()) {
                        int modelId = Integer.parseInt(txt);
                        nativeSetPedModelId(modelId);
                        Toast.makeText(mActivity, "Đang đổi nhân vật ID " + modelId, Toast.LENGTH_SHORT).show();
                    }
                } catch (Throwable ignored) {
                }
            }
        });
        topControls.addView(applyIdBtn);
        parent.addView(topControls);

        // Two clean tabs: "Đổi hình dạng nhân vật" vs "Đổi trang phục Tommy"
        final LinearLayout skinListContainer = new LinearLayout(mActivity);
        skinListContainer.setOrientation(LinearLayout.VERTICAL);

        LinearLayout tabRow = new LinearLayout(mActivity);
        tabRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams tabRowLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        tabRowLp.topMargin = dp(6);
        tabRowLp.bottomMargin = dp(4);
        tabRow.setLayoutParams(tabRowLp);

        Button charTabBtn = createStyledButton("Hình dạng nhân vật (16)", 0xFF6A1B9A);
        charTabBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        charTabBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                populateSkinList(skinListContainer, CHARACTER_ENTRIES, false);
            }
        });
        LinearLayout.LayoutParams tabLp1 = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        tabLp1.rightMargin = dp(6);
        tabRow.addView(charTabBtn, tabLp1);

        Button outfitTabBtn = createStyledButton("Trang phục Tommy (12)", 0xFF00695C);
        outfitTabBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        outfitTabBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                populateSkinList(skinListContainer, OUTFIT_ENTRIES, true);
            }
        });
        LinearLayout.LayoutParams tabLp2 = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        tabRow.addView(outfitTabBtn, tabLp2);

        parent.addView(tabRow);
        parent.addView(skinListContainer);

        // Show Tommy's outfits by default (user can tap the other tab to switch immediately)
        populateSkinList(skinListContainer, OUTFIT_ENTRIES, true);
    }

    private void populateSkinList(LinearLayout container, NamedSkinEntry[] entries, final boolean isOutfit) {
        container.removeAllViews();
        int btnColor = isOutfit ? 0xFF1E3A3A : 0xFF332645;
        for (int i = 0; i < entries.length; i += 2) {
            LinearLayout row = new LinearLayout(mActivity);
            row.setOrientation(LinearLayout.HORIZONTAL);
            for (int j = 0; j < 2; ++j) {
                if (i + j >= entries.length) break;
                final NamedSkinEntry entry = entries[i + j];
                Button btn = createStyledButton(entry.label, btnColor);
                btn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
                btn.setOnClickListener(new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        try {
                            if (isOutfit) {
                                nativeSetOutfit(entry.internalName);
                                Toast.makeText(mActivity, "Đổi trang phục: " + entry.label,
                                        Toast.LENGTH_SHORT).show();
                            } else if (entry.modelId >= 0) {
                                nativeSetPedModelId(entry.modelId);
                                Toast.makeText(mActivity, "Đổi nhân vật: " + entry.label,
                                        Toast.LENGTH_SHORT).show();
                            } else {
                                nativeSetSpecialCharacter(entry.internalName);
                                Toast.makeText(mActivity, "Đổi nhân vật: " + entry.label,
                                        Toast.LENGTH_SHORT).show();
                            }
                        } catch (Throwable ignored) {
                        }
                    }
                });
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                        0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
                lp.setMargins(dp(3), dp(3), dp(3), dp(3));
                row.addView(btn, lp);
            }
            container.addView(row);
        }
    }

    private static class VehicleEntry {
        final int id;
        final String name;
        VehicleEntry(int id, String name) {
            this.id = id;
            this.name = name;
        }
    }

    private static class VehicleCategory {
        final String title;
        final VehicleEntry[] items;
        VehicleCategory(String title, VehicleEntry[] items) {
            this.title = title;
            this.items = items;
        }
    }

    // Complete GTA: Vice City vehicle roster (all 107 IDs from 130 to 236)
    private static final VehicleCategory[] VEHICLE_CATEGORIES = new VehicleCategory[] {
        new VehicleCategory("Siêu xe & Thể thao", new VehicleEntry[] {
            new VehicleEntry(132, "Stinger"),
            new VehicleEntry(141, "Infernus"),
            new VehicleEntry(145, "Cheetah"),
            new VehicleEntry(159, "Banshee"),
            new VehicleEntry(169, "Stallion"),
            new VehicleEntry(205, "Sabre"),
            new VehicleEntry(206, "Sabre Turbo"),
            new VehicleEntry(207, "Phoenix"),
            new VehicleEntry(210, "Comet"),
            new VehicleEntry(211, "Deluxo"),
            new VehicleEntry(224, "Hotring Racer"),
            new VehicleEntry(226, "Blista Compact"),
            new VehicleEntry(232, "Hotring Racer A"),
            new VehicleEntry(233, "Hotring Racer B"),
            new VehicleEntry(234, "Bloodring Banger A"),
            new VehicleEntry(235, "Bloodring Banger B"),
        }),
        new VehicleCategory("Xe máy & Mô tô", new VehicleEntry[] {
            new VehicleEntry(166, "Angel"),
            new VehicleEntry(178, "Pizza Boy"),
            new VehicleEntry(191, "PCJ 600"),
            new VehicleEntry(192, "Faggio"),
            new VehicleEntry(193, "Freeway"),
            new VehicleEntry(198, "Sanchez"),
        }),
        new VehicleCategory("Cảnh sát, Quân đội & Cứu hộ", new VehicleEntry[] {
            new VehicleEntry(137, "Firetruck (Cứu hỏa)"),
            new VehicleEntry(146, "Ambulance (Cứu thương)"),
            new VehicleEntry(147, "FBI Washington"),
            new VehicleEntry(156, "Police (Cảnh sát)"),
            new VehicleEntry(157, "Enforcer (SWAT)"),
            new VehicleEntry(158, "Securicar"),
            new VehicleEntry(162, "Rhino (Xe tăng)"),
            new VehicleEntry(163, "Barracks OL (Quân đội)"),
            new VehicleEntry(200, "Patriot"),
            new VehicleEntry(220, "FBI Rancher"),
            new VehicleEntry(236, "VCPD Cheetah"),
        }),
        new VehicleCategory("Máy bay & Trực thăng", new VehicleEntry[] {
            new VehicleEntry(155, "Hunter (Trực thăng chiến đấu)"),
            new VehicleEntry(165, "Chopper (Trực thăng)"),
            new VehicleEntry(177, "Sea Sparrow"),
            new VehicleEntry(180, "Airtrain"),
            new VehicleEntry(181, "Deaddodo"),
            new VehicleEntry(190, "Skimmer (Thủy phi cơ)"),
            new VehicleEntry(194, "RC Baron"),
            new VehicleEntry(195, "RC Raider"),
            new VehicleEntry(199, "Sparrow"),
            new VehicleEntry(217, "Maverick"),
            new VehicleEntry(218, "VCN Maverick"),
            new VehicleEntry(227, "Police Maverick"),
            new VehicleEntry(231, "RC Goblin"),
        }),
        new VehicleCategory("Tàu & Thuyền", new VehicleEntry[] {
            new VehicleEntry(136, "Rio"),
            new VehicleEntry(160, "Predator (Cano cảnh sát)"),
            new VehicleEntry(176, "Squalo"),
            new VehicleEntry(182, "Speeder"),
            new VehicleEntry(183, "Reefer"),
            new VehicleEntry(184, "Tropic"),
            new VehicleEntry(202, "Coast Guard"),
            new VehicleEntry(203, "Dinghy"),
            new VehicleEntry(214, "Marquis"),
            new VehicleEntry(223, "Jetmax"),
        }),
        new VehicleCategory("Xe phổ thông & Cổ điển", new VehicleEntry[] {
            new VehicleEntry(130, "Landstalker"),
            new VehicleEntry(131, "Idaho"),
            new VehicleEntry(134, "Perennial"),
            new VehicleEntry(135, "Sentinel"),
            new VehicleEntry(139, "Stretch (Limousine)"),
            new VehicleEntry(140, "Manana"),
            new VehicleEntry(142, "Voodoo"),
            new VehicleEntry(148, "Moonbeam"),
            new VehicleEntry(149, "Esperanto"),
            new VehicleEntry(150, "Taxi"),
            new VehicleEntry(151, "Washington"),
            new VehicleEntry(152, "Bobcat"),
            new VehicleEntry(154, "BF Injection"),
            new VehicleEntry(164, "Cuban Hermes"),
            new VehicleEntry(168, "Cabbie"),
            new VehicleEntry(172, "Romero's Hearse"),
            new VehicleEntry(174, "Sentinel XS"),
            new VehicleEntry(175, "Admiral"),
            new VehicleEntry(188, "Zebra Cab"),
            new VehicleEntry(196, "Glendale"),
            new VehicleEntry(197, "Oceanic"),
            new VehicleEntry(201, "Love Fist"),
            new VehicleEntry(204, "Hermes"),
            new VehicleEntry(208, "Walton"),
            new VehicleEntry(209, "Regina"),
            new VehicleEntry(216, "Kaufman Cab"),
            new VehicleEntry(219, "Rancher"),
            new VehicleEntry(221, "Virgo"),
            new VehicleEntry(222, "Greenwood"),
            new VehicleEntry(225, "Sandking"),
            new VehicleEntry(230, "Mesa Grande"),
        }),
        new VehicleCategory("Xe tải, Buýt & Đặc biệt", new VehicleEntry[] {
            new VehicleEntry(133, "Linerunner"),
            new VehicleEntry(138, "Trashmaster"),
            new VehicleEntry(143, "Pony"),
            new VehicleEntry(144, "Mule"),
            new VehicleEntry(153, "Mr Whoopee (Xe kem)"),
            new VehicleEntry(161, "Bus"),
            new VehicleEntry(167, "Coach"),
            new VehicleEntry(170, "Rumpo"),
            new VehicleEntry(171, "RC Bandit"),
            new VehicleEntry(173, "Packer"),
            new VehicleEntry(179, "Gang Burrito"),
            new VehicleEntry(185, "Flatbed"),
            new VehicleEntry(186, "Yankee"),
            new VehicleEntry(187, "Caddy (Xe golf)"),
            new VehicleEntry(189, "Top Fun"),
            new VehicleEntry(212, "Burrito"),
            new VehicleEntry(213, "Spand Express"),
            new VehicleEntry(215, "Baggage Handler"),
            new VehicleEntry(228, "Boxville"),
            new VehicleEntry(229, "Benson"),
        }),
    };

    private void buildVehicleSpawner(LinearLayout parent) {
        final LinearLayout listContainer = new LinearLayout(mActivity);
        listContainer.setOrientation(LinearLayout.VERTICAL);

        LinearLayout tabRow1 = new LinearLayout(mActivity);
        tabRow1.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout tabRow2 = new LinearLayout(mActivity);
        tabRow2.setOrientation(LinearLayout.HORIZONTAL);

        for (int i = 0; i < VEHICLE_CATEGORIES.length; ++i) {
            final int catIdx = i;
            Button tabBtn = createStyledButton(VEHICLE_CATEGORIES[i].title, 0xFF3949AB);
            tabBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
            tabBtn.setOnClickListener(new View.OnClickListener() {
                @Override
                public void onClick(View v) {
                    populateVehicleList(listContainer, VEHICLE_CATEGORIES[catIdx]);
                }
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            lp.setMargins(dp(2), dp(2), dp(2), dp(4));
            if (i < 4) {
                tabRow1.addView(tabBtn, lp);
            } else {
                tabRow2.addView(tabBtn, lp);
            }
        }

        parent.addView(tabRow1);
        parent.addView(tabRow2);
        parent.addView(listContainer);

        // Default to first category (Siêu xe & Thể thao)
        populateVehicleList(listContainer, VEHICLE_CATEGORIES[0]);
    }

    private void populateVehicleList(LinearLayout container, VehicleCategory cat) {
        container.removeAllViews();
        for (int i = 0; i < cat.items.length; i += 2) {
            LinearLayout row = new LinearLayout(mActivity);
            row.setOrientation(LinearLayout.HORIZONTAL);

            for (int j = 0; j < 2; ++j) {
                if (i + j >= cat.items.length) break;
                final VehicleEntry entry = cat.items[i + j];
                Button btn = createStyledButton("[" + entry.id + "] " + entry.name, 0xFF282D42);
                btn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
                btn.setOnClickListener(new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        try {
                            nativeSpawnVehicle(entry.id);
                            Toast.makeText(mActivity, "Đang gọi xe: " + entry.name + " (" + entry.id + ")",
                                    Toast.LENGTH_SHORT).show();
                            toggleMenu();
                        } catch (Throwable ignored) {
                        }
                    }
                });
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                        0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
                lp.setMargins(dp(3), dp(3), dp(3), dp(3));
                row.addView(btn, lp);
            }
            container.addView(row);
        }
    }

    // --- GTA V Weapon Wheel View ---
    private static class WeaponWheelView extends View {
        private static final String[] LABELS = {
            "Tay không", "Katana", "Lựu đạn", "Python",
            "Spaz 12", "MP5", "M4", "Minigun"
        };
        private static final int[] WEAPON_IDS = {
            0, 10, 12, 18, 21, 25, 26, 33
        };

        private final Paint mBgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint mSlicePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint mActivePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint mBorderPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint mTextPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint mCenterPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF mOuterRect = new RectF();

        private int mSelectedIndex = 0;

        WeaponWheelView(Context ctx) {
            super(ctx);
            mBgPaint.setColor(0x66000000);
            mSlicePaint.setColor(0xCC1C2030);
            mActivePaint.setColor(0xEEFF4081);
            mBorderPaint.setColor(0xFF80DEEA);
            mBorderPaint.setStyle(Paint.Style.STROKE);
            mBorderPaint.setStrokeWidth(4f);
            mCenterPaint.setColor(0xEE10121C);

            mTextPaint.setColor(Color.WHITE);
            mTextPaint.setTextAlign(Paint.Align.CENTER);
            mTextPaint.setTypeface(Typeface.DEFAULT_BOLD);
            mTextPaint.setTextSize(TypedValue.applyDimension(
                    TypedValue.COMPLEX_UNIT_SP, 13f, ctx.getResources().getDisplayMetrics()));
        }

        void resetSelection() {
            mSelectedIndex = 0;
            invalidate();
        }

        void updateTouch(float x, float y) {
            float cx = getWidth() * 0.5f;
            float cy = getHeight() * 0.5f;
            float dx = x - cx;
            float dy = y - cy;
            if (dx * dx + dy * dy < 900f) {
                return;
            }
            double angle = Math.toDegrees(Math.atan2(dy, dx)); // -180..180
            angle = (angle + 360.0 + 22.5) % 360.0;
            int idx = (int) (angle / 45.0) % LABELS.length;
            if (idx != mSelectedIndex) {
                mSelectedIndex = idx;
                invalidate();
            }
        }

        int getSelectedWeaponId() {
            return WEAPON_IDS[mSelectedIndex];
        }

        @Override
        protected void onDraw(Canvas canvas) {
            float w = getWidth();
            float h = getHeight();
            canvas.drawRect(0, 0, w, h, mBgPaint);

            float cx = w * 0.5f;
            float cy = h * 0.5f;
            float radius = Math.min(w, h) * 0.34f;
            float innerRadius = radius * 0.36f;

            mOuterRect.set(cx - radius, cy - radius, cx + radius, cy + radius);

            for (int i = 0; i < LABELS.length; ++i) {
                float startAngle = i * 45f - 22.5f;
                Paint p = (i == mSelectedIndex) ? mActivePaint : mSlicePaint;
                canvas.drawArc(mOuterRect, startAngle, 44f, true, p);
                canvas.drawArc(mOuterRect, startAngle, 44f, true, mBorderPaint);

                double rad = Math.toRadians(i * 45.0);
                float tx = cx + (float) (Math.cos(rad) * radius * 0.68f);
                float ty = cy + (float) (Math.sin(rad) * radius * 0.68f) + 8f;
                canvas.drawText(LABELS[i], tx, ty, mTextPaint);
            }

            canvas.drawCircle(cx, cy, innerRadius, mCenterPaint);
            canvas.drawCircle(cx, cy, innerRadius, mBorderPaint);
            canvas.drawText(LABELS[mSelectedIndex], cx, cy + 8f, mTextPaint);
        }
    }

    // --- Non-blocking Window.Callback Observer ---
    private class TouchObserverCallback implements Window.Callback {
        private final Window.Callback mBase;

        TouchObserverCallback(Window.Callback base) {
            mBase = base;
        }

        @Override
        public boolean dispatchTouchEvent(MotionEvent event) {
            try {
                int action = event.getActionMasked();
                float x = event.getRawX();
                float y = event.getRawY();

                // 1. If Weapon Wheel is active, consume drag & release
                if (mWheelActive && mWheelView != null) {
                    if (action == MotionEvent.ACTION_MOVE) {
                        mWheelView.updateTouch(x, y);
                    } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
                        mPendingWheelHold = false;
                        mHandler.removeCallbacks(mActivateWheelTask);
                        int weaponId = mWheelView.getSelectedWeaponId();
                        mWheelView.setVisibility(View.GONE);
                        mWheelActive = false;
                        try {
                            nativeSelectWeapon(weaponId);
                            nativeSetTimeScale(1.0f);
                        } catch (Throwable t) {
                            safeLog("weaponWheel native EXCEPTION: " + t);
                        }
                    }
                    return true;
                }

                // 2. Detect top-right long-press (>200ms) to open Weapon Wheel when menu is closed
                if (!mMenuVisible) {
                    int screenW = mActivity.getResources().getDisplayMetrics().widthPixels;
                    int screenH = mActivity.getResources().getDisplayMetrics().heightPixels;
                    if (action == MotionEvent.ACTION_DOWN && event.getPointerCount() == 1) {
                        if (x > screenW * 0.78f && y < screenH * 0.25f) {
                            mPendingWheelHold = true;
                            mHoldStartX = x;
                            mHoldStartY = y;
                            mHandler.removeCallbacks(mActivateWheelTask);
                            mHandler.postDelayed(mActivateWheelTask, 200);
                        }
                    } else if (action == MotionEvent.ACTION_MOVE && mPendingWheelHold) {
                        float dx = x - mHoldStartX;
                        float dy = y - mHoldStartY;
                        if (dx * dx + dy * dy > dp(32) * dp(32)) {
                            mPendingWheelHold = false;
                            mHandler.removeCallbacks(mActivateWheelTask);
                        }
                    } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL
                            || action == MotionEvent.ACTION_POINTER_DOWN) {
                        mPendingWheelHold = false;
                        mHandler.removeCallbacks(mActivateWheelTask);
                    }
                }

                // 3. Detect 4 consecutive single-finger taps within 600ms to toggle Mod Menu
                if (action == MotionEvent.ACTION_DOWN && event.getPointerCount() == 1) {
                    long now = android.os.SystemClock.uptimeMillis();
                    float maxDist = dp(120);
                    if (mTapCount > 0) {
                        float dx = x - mLastTapX;
                        float dy = y - mLastTapY;
                        if (now - mTapTimes[0] > 600 || (dx * dx + dy * dy) > maxDist * maxDist) {
                            mTapCount = 0;
                        }
                    }
                    mTapTimes[mTapCount++] = now;
                    mLastTapX = x;
                    mLastTapY = y;

                    if (mTapCount >= 4) {
                        if (mTapTimes[3] - mTapTimes[0] <= 600) {
                            mTapCount = 0;
                            mPendingWheelHold = false;
                            mHandler.removeCallbacks(mActivateWheelTask);
                            toggleMenu();
                            return true;
                        }
                        mTapCount = 0;
                    }
                }
            } catch (Throwable t) {
                safeLog("dispatchTouchEvent EXCEPTION: " + t);
            }

            return mBase != null && mBase.dispatchTouchEvent(event);
        }

        @Override public boolean dispatchKeyEvent(KeyEvent event) { return mBase.dispatchKeyEvent(event); }
        @Override public boolean dispatchKeyShortcutEvent(KeyEvent event) { return mBase.dispatchKeyShortcutEvent(event); }
        @Override public boolean dispatchTrackballEvent(MotionEvent event) { return mBase.dispatchTrackballEvent(event); }
        @Override public boolean dispatchGenericMotionEvent(MotionEvent event) { return mBase.dispatchGenericMotionEvent(event); }
        @Override public boolean dispatchPopulateAccessibilityEvent(AccessibilityEvent event) { return mBase.dispatchPopulateAccessibilityEvent(event); }
        @Override public View onCreatePanelView(int featureId) { return mBase.onCreatePanelView(featureId); }
        @Override public boolean onCreatePanelMenu(int featureId, Menu menu) { return mBase.onCreatePanelMenu(featureId, menu); }
        @Override public boolean onPreparePanel(int featureId, View view, Menu menu) { return mBase.onPreparePanel(featureId, view, menu); }
        @Override public boolean onMenuOpened(int featureId, Menu menu) { return mBase.onMenuOpened(featureId, menu); }
        @Override public boolean onMenuItemSelected(int featureId, MenuItem item) { return mBase.onMenuItemSelected(featureId, item); }
        @Override public void onWindowAttributesChanged(WindowManager.LayoutParams attrs) { mBase.onWindowAttributesChanged(attrs); }
        @Override public void onContentChanged() { mBase.onContentChanged(); }
        @Override public void onWindowFocusChanged(boolean hasFocus) { mBase.onWindowFocusChanged(hasFocus); }
        @Override public void onAttachedToWindow() { mBase.onAttachedToWindow(); }
        @Override public void onDetachedFromWindow() { mBase.onDetachedFromWindow(); }
        @Override public void onPanelClosed(int featureId, Menu menu) { mBase.onPanelClosed(featureId, menu); }
        @Override public boolean onSearchRequested() { return mBase.onSearchRequested(); }
        @Override public boolean onSearchRequested(SearchEvent searchEvent) { return mBase.onSearchRequested(searchEvent); }
        @Override public ActionMode onWindowStartingActionMode(ActionMode.Callback callback) { return mBase.onWindowStartingActionMode(callback); }
        @Override public ActionMode onWindowStartingActionMode(ActionMode.Callback callback, int type) { return mBase.onWindowStartingActionMode(callback, type); }
        @Override public void onActionModeStarted(ActionMode mode) { mBase.onActionModeStarted(mode); }
        @Override public void onActionModeFinished(ActionMode mode) { mBase.onActionModeFinished(mode); }
    }
}
