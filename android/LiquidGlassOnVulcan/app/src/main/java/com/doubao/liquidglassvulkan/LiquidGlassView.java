package com.doubao.liquidglassvulkan;

import android.content.Context;
import android.graphics.Rect;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;

/**
 * SurfaceView backed by the native Vulkan renderer.
 *
 * The native side owns the VkInstance/VkDevice/swapchain and runs its own render
 * thread. Java only forwards surface lifecycle and parameter changes.
 */
public final class LiquidGlassView extends SurfaceView implements SurfaceHolder.Callback {

    static {
        System.loadLibrary("liquidglassapp");
    }

    private long handle;
    private boolean started;
    private int lastWidth;
    private int lastHeight;

    public LiquidGlassView(Context context) {
        super(context);
        setFocusable(true);
        setFocusableInTouchMode(true);
        getHolder().addCallback(this);
        handle = nativeCreate();
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        if (handle == 0L) {
            handle = nativeCreate();
        }
        Rect frame = holder.getSurfaceFrame();
        int width = frame.width() > 0 ? frame.width() : getWidth();
        int height = frame.height() > 0 ? frame.height() : getHeight();
        start(holder.getSurface(), width, height);
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        if (handle == 0L) return;
        lastWidth = width;
        lastHeight = height;
        nativeResize(handle, width, height);
        if (!started) {
            start(holder.getSurface(), width, height);
        }
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        stop();
    }

    private void start(Surface surface, int width, int height) {
        if (handle == 0L || started) return;
        started = nativeStart(handle, surface, getContext().getAssets(), width, height);
        if (started) {
            lastWidth = width;
            lastHeight = height;
        }
    }

    private void stop() {
        if (handle != 0L && started) {
            nativeStop(handle);
            started = false;
        }
    }

    public void setParams(float radius, float corner, float refractionHeight,
                          float refractionAmount, float dispersion, float shadow,
                          float tint, float edgeHighlight) {
        if (handle != 0L) {
            nativeSetParams(handle, radius, corner, refractionHeight, refractionAmount,
                    dispersion, shadow, tint, edgeHighlight);
        }
    }

    public float getFps() {
        return handle == 0L ? 0.0f : nativeGetFps(handle);
    }

    public String getLastError() {
        return handle == 0L ? "native handle is null" : nativeGetError(handle);
    }

    /** Idempotent teardown; safe to call from Activity.onDestroy and detach. */
    public void shutdown() {
        stop();
        if (handle != 0L) {
            nativeDestroy(handle);
            handle = 0L;
        }
    }

    @Override
    protected void onDetachedFromWindow() {
        shutdown();
        super.onDetachedFromWindow();
    }

    private native long nativeCreate();

    private native boolean nativeStart(long handle, Surface surface,
                                       android.content.res.AssetManager assets,
                                       int width, int height);

    private native void nativeStop(long handle);

    private native void nativeResize(long handle, int width, int height);

    private native void nativeSetParams(long handle, float radius, float corner,
                                        float refractionHeight, float refractionAmount,
                                        float dispersion, float shadow,
                                        float tint, float edgeHighlight);

    private native float nativeGetFps(long handle);

    private native String nativeGetError(long handle);

    private native void nativeDestroy(long handle);
}
