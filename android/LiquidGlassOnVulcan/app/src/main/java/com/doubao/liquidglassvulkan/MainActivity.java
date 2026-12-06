package com.doubao.liquidglassvulkan;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;
import android.widget.Toast;

import java.util.Locale;

/**
 * Liquid Glass On Vulcan — Vulkan 1.1 blur + glass compositor demo.
 * UI is intentionally minimal: one full-screen glass panel over a wallpaper,
 * with six live parameters and three presets.
 */
public class MainActivity extends Activity {

    private LiquidGlassView glassView;
    private TextView fpsText;
    private TextView statusText;
    private final Handler handler = new Handler(Looper.getMainLooper());

    private SeekBar radiusBar;
    private SeekBar cornerBar;
    private SeekBar refractionHeightBar;
    private SeekBar refractionAmountBar;
    private SeekBar dispersionBar;
    private SeekBar shadowBar;
    private TextView radiusValue;
    private TextView cornerValue;
    private TextView refractionHeightValue;
    private TextView refractionAmountValue;
    private TextView dispersionValue;
    private TextView shadowValue;

    private String lastError = "";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        Window window = getWindow();
        window.setStatusBarColor(Color.TRANSPARENT);
        window.setNavigationBarColor(0x66000000);
        window.getDecorView().setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                        | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);

        FrameLayout root = new FrameLayout(this);
        glassView = new LiquidGlassView(this);
        root.addView(glassView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        root.addView(buildOverlay(), new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        setContentView(root);

        applyParams();
        handler.postDelayed(pollRunnable, 700);
    }

    private View buildOverlay() {
        LinearLayout overlay = new LinearLayout(this);
        overlay.setOrientation(LinearLayout.VERTICAL);

        LinearLayout top = new LinearLayout(this);
        top.setOrientation(LinearLayout.HORIZONTAL);
        top.setGravity(Gravity.TOP);
        top.setPadding(dp(26), dp(42), dp(26), 0);

        LinearLayout titleBlock = new LinearLayout(this);
        titleBlock.setOrientation(LinearLayout.VERTICAL);
        TextView title = new TextView(this);
        title.setText("Liquid Glass");
        title.setTextColor(0xFFF2F7FF);
        title.setTextSize(28);
        title.setTypeface(Typeface.create("sans-serif", Typeface.BOLD));
        title.setShadowLayer(dp(12), 0, dp(2), 0x99000000);
        TextView subtitle = new TextView(this);
        subtitle.setText("ON VULCAN  ·  VULKAN 1.1  ·  COMPUTE BLUR + GLASS");
        subtitle.setTextColor(0xCC9FB6D8);
        subtitle.setTextSize(10);
        subtitle.setLetterSpacing(0.08f);
        subtitle.setPadding(0, dp(4), 0, 0);
        titleBlock.addView(title);
        titleBlock.addView(subtitle);

        LinearLayout fpsBlock = new LinearLayout(this);
        fpsBlock.setOrientation(LinearLayout.VERTICAL);
        fpsBlock.setGravity(Gravity.END);
        fpsText = new TextView(this);
        fpsText.setText("-- FPS");
        fpsText.setTextColor(0xFF8CE7D2);
        fpsText.setTextSize(13);
        fpsText.setTypeface(Typeface.create("monospace", Typeface.BOLD));
        fpsText.setGravity(Gravity.END);
        statusText = new TextView(this);
        statusText.setText("RGBA8 · GENERAL");
        statusText.setTextColor(0xAA9FB6D8);
        statusText.setTextSize(9);
        statusText.setGravity(Gravity.END);
        statusText.setPadding(0, dp(4), 0, 0);
        fpsBlock.addView(fpsText);
        fpsBlock.addView(statusText);

        top.addView(titleBlock, new LinearLayout.LayoutParams(0,
                ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));
        top.addView(fpsBlock, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        overlay.addView(top, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        View spacer = new View(this);
        overlay.addView(spacer, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1.0f));

        overlay.addView(buildControlCard(), new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return overlay;
    }

    private View buildControlCard() {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(20), dp(16), dp(20), dp(18));

        GradientDrawable cardBackground = new GradientDrawable();
        cardBackground.setColor(0xB30A1220);
        cardBackground.setCornerRadii(new float[]{dp(26), dp(26), dp(26), dp(26), 0, 0, 0, 0});
        cardBackground.setStroke(dp(1), 0x33FFFFFF);
        card.setBackground(cardBackground);

        LinearLayout header = new LinearLayout(this);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);
        TextView headerTitle = new TextView(this);
        headerTitle.setText("玻璃参数");
        headerTitle.setTextColor(0xFFEAF2FF);
        headerTitle.setTextSize(14);
        headerTitle.setTypeface(Typeface.create("sans-serif", Typeface.BOLD));
        TextView headerHint = new TextView(this);
        headerHint.setText("拖动滑杆实时重算");
        headerHint.setTextColor(0xAA8FA6C8);
        headerHint.setTextSize(10);
        headerHint.setGravity(Gravity.END);
        header.addView(headerTitle, new LinearLayout.LayoutParams(0,
                ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));
        header.addView(headerHint, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        card.addView(header, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        radiusBar = addSlider(card, "模糊半径", 1, 72, 8, value -> {
            radiusValue.setText(value + " px");
            applyParams();
        });
        radiusValue = (TextView) radiusBar.getTag();
        cornerBar = addSlider(card, "圆角", 0, 120, 48, value -> {
            cornerValue.setText(value + " px");
            applyParams();
        });
        cornerValue = (TextView) cornerBar.getTag();
        refractionHeightBar = addSlider(card, "折射环厚度", 0, 120, 72, value -> {
            refractionHeightValue.setText(value + " px");
            applyParams();
        });
        refractionHeightValue = (TextView) refractionHeightBar.getTag();
        refractionAmountBar = addSlider(card, "折射位移", 0, 100, 40, value -> {
            refractionAmountValue.setText(value + " px");
            applyParams();
        });
        refractionAmountValue = (TextView) refractionAmountBar.getTag();
        dispersionBar = addSlider(card, "色散", 0, 100, 80, value -> {
            dispersionValue.setText(String.format(Locale.US, "%.2f", value / 100.0f));
            applyParams();
        });
        dispersionValue = (TextView) dispersionBar.getTag();
        dispersionValue.setText("0.80");
        shadowBar = addSlider(card, "投影", 0, 80, 28, value -> {
            shadowValue.setText(value + " px");
            applyParams();
        });
        shadowValue = (TextView) shadowBar.getTag();

        LinearLayout presets = new LinearLayout(this);
        presets.setOrientation(LinearLayout.HORIZONTAL);
        presets.setPadding(0, dp(10), 0, 0);
        addPresetButton(presets, "清透", 14, 78, 36, 14, 0, 8);
        addPresetButton(presets, "柔雾", 32, 56, 72, 34, 0, 28);
        addPresetButton(presets, "强折射", 44, 42, 96, 64, 100, 44);
        addPresetButton(presets, "折射测试", 4, 32, 120, 100, 100, 24);
        card.addView(presets, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return card;
    }

    private SeekBar addSlider(LinearLayout parent, String label, int min, int max, int initial,
                              IntConsumer onChange) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.VERTICAL);
        row.setPadding(0, dp(8), 0, 0);

        LinearLayout labelRow = new LinearLayout(this);
        labelRow.setOrientation(LinearLayout.HORIZONTAL);
        TextView name = new TextView(this);
        name.setText(label);
        name.setTextColor(0xFFDCE8FA);
        name.setTextSize(12);
        TextView value = new TextView(this);
        value.setText(initial + " px");
        value.setTextColor(0xFF8CE7D2);
        value.setTextSize(11);
        value.setTypeface(Typeface.create("monospace", Typeface.BOLD));
        value.setGravity(Gravity.END);
        labelRow.addView(name, new LinearLayout.LayoutParams(0,
                ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f));
        labelRow.addView(value, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        SeekBar bar = new SeekBar(this);
        bar.setMax(max - min);
        bar.setProgress(initial - min);
        bar.setPadding(0, dp(4), 0, 0);
        bar.setTag(value);
        bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                onChange.accept(progress + min);
            }

            @Override
            public void onStartTrackingTouch(SeekBar seekBar) {
            }

            @Override
            public void onStopTrackingTouch(SeekBar seekBar) {
            }
        });
        row.addView(labelRow, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        row.addView(bar, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(28)));
        parent.addView(row, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return bar;
    }

    private void addPresetButton(LinearLayout parent, String label, int radius, int corner,
                                 int refractionHeight, int refractionAmount,
                                 int dispersionPercent, int shadow) {
        Button button = new Button(this);
        button.setText(label);
        button.setAllCaps(false);
        button.setTextSize(11);
        button.setTextColor(0xFFEAF2FF);
        GradientDrawable background = new GradientDrawable();
        background.setColor(0x33FFFFFF);
        background.setCornerRadius(dp(14));
        background.setStroke(dp(1), 0x44FFFFFF);
        button.setBackground(background);
        button.setPadding(0, 0, 0, 0);
        button.setOnClickListener(v -> {
            radiusBar.setProgress(radius - 1);
            cornerBar.setProgress(corner);
            refractionHeightBar.setProgress(refractionHeight);
            refractionAmountBar.setProgress(refractionAmount);
            dispersionBar.setProgress(dispersionPercent);
            shadowBar.setProgress(shadow);
            applyParams();
        });
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(0, dp(38), 1.0f);
        params.setMargins(dp(3), 0, dp(3), 0);
        parent.addView(button, params);
    }

    private void applyParams() {
        if (glassView == null) return;
        glassView.setParams(
                radiusBar.getProgress() + 1,
                cornerBar.getProgress(),
                refractionHeightBar.getProgress(),
                refractionAmountBar.getProgress(),
                dispersionBar.getProgress() / 100.0f,
                shadowBar.getProgress(),
                0.07f,
                0.18f);
    }

    private final Runnable pollRunnable = new Runnable() {
        @Override
        public void run() {
            if (glassView != null) {
                float fps = glassView.getFps();
                if (fps > 0.0f) {
                    fpsText.setText(String.format(Locale.US, "%.1f FPS", fps));
                }
                String error = glassView.getLastError();
                if (error != null && !error.isEmpty() && !error.equals(lastError)) {
                    lastError = error;
                    statusText.setText("VULKAN ERROR");
                    Toast.makeText(MainActivity.this, error, Toast.LENGTH_LONG).show();
                }
            }
            handler.postDelayed(this, 500);
        }
    };

    @Override
    protected void onDestroy() {
        handler.removeCallbacksAndMessages(null);
        if (glassView != null) glassView.shutdown();
        super.onDestroy();
    }

    private int dp(float value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    private interface IntConsumer {
        void accept(int value);
    }
}
