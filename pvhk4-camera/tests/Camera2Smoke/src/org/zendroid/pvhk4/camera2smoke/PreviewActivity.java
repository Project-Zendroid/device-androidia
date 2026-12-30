package org.zendroid.pvhk4.camera2smoke;

import android.app.Activity;
import android.graphics.SurfaceTexture;
import android.os.Bundle;
import android.view.TextureView;
import android.view.WindowManager;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicInteger;

public final class PreviewActivity extends Activity implements TextureView.SurfaceTextureListener {
    final CountDownLatch surfaceReady = new CountDownLatch(1);
    final AtomicInteger displayedFrames = new AtomicInteger();
    volatile SurfaceTexture texture;

    @Override
    public void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        TextureView preview = new TextureView(this);
        preview.setSurfaceTextureListener(this);
        setContentView(preview);
    }

    @Override
    public void onSurfaceTextureAvailable(SurfaceTexture surface, int width, int height) {
        surface.setDefaultBufferSize(640, 480);
        texture = surface;
        surfaceReady.countDown();
    }

    @Override
    public void onSurfaceTextureSizeChanged(SurfaceTexture surface, int width, int height) {}

    @Override
    public boolean onSurfaceTextureDestroyed(SurfaceTexture surface) {
        texture = null;
        return true;
    }

    @Override
    public void onSurfaceTextureUpdated(SurfaceTexture surface) {
        displayedFrames.incrementAndGet();
    }
}
