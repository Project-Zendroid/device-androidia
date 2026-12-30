package org.zendroid.pvhk4.camera2smoke;

import android.app.Activity;
import android.app.Instrumentation;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureFailure;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.CaptureResult;
import android.hardware.camera2.TotalCaptureResult;
import android.media.Image;
import android.media.ImageReader;
import android.media.MediaExtractor;
import android.media.MediaFormat;
import android.media.MediaRecorder;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Size;
import android.view.Surface;
import java.io.File;
import java.io.FileOutputStream;
import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.Comparator;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

public final class Camera2Smoke extends Instrumentation {
    private static final int TIMEOUT_SECONDS = 15;
    private final StringBuilder report = new StringBuilder();
    private Handler handler;
    private Bundle arguments;

    @Override
    public void onCreate(Bundle arguments) {
        this.arguments = arguments;
        start();
    }

    @Override
    public void onStart() {
        HandlerThread thread = new HandlerThread("camera2-smoke");
        thread.start();
        handler = new Handler(thread.getLooper());
        PreviewActivity activity = null;
        Bundle result = new Bundle();
        int code = Activity.RESULT_CANCELED;
        try {
            CameraManager manager = getTargetContext().getSystemService(CameraManager.class);
            String[] ids = manager.getCameraIdList();
            check(Arrays.asList(ids).containsAll(List.of("0", "1")),
                    "Expected both internal IDs, got " + Arrays.toString(ids));
            Intent intent = new Intent(getTargetContext(), PreviewActivity.class);
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            activity = (PreviewActivity) startActivitySync(intent);
            check(activity.surfaceReady.await(TIMEOUT_SECONDS, TimeUnit.SECONDS),
                    "Preview surface creation timed out");
            int loops = Integer.parseInt(arguments.getString("loops", "1"));
            check(loops >= 1 && loops <= 20, "loops must be within 1..20");
            boolean video = Boolean.parseBoolean(arguments.getString("video", "false"));
            Surface surface = new Surface(activity.texture);
            try {
                for (int loop = 0; loop < loops; loop++) {
                    exercise(manager, activity, surface, "0",
                            CameraCharacteristics.LENS_FACING_BACK, video);
                    exercise(manager, activity, surface, "1",
                            CameraCharacteristics.LENS_FACING_FRONT, video);
                }
            } finally {
                surface.release();
            }
            code = Activity.RESULT_OK;
        } catch (Exception | AssertionError error) {
            report.append(android.util.Log.getStackTraceString(error)).append('\n');
        } finally {
            if (activity != null) {
                runOnMainSync(activity::finish);
            }
            thread.quitSafely();
            result.putString("stream", "\n" + report);
            finish(code, result);
        }
    }

    private void exercise(CameraManager manager, PreviewActivity activity, Surface preview,
            String id, int facing, boolean video) throws Exception {
        CameraCharacteristics metadata = manager.getCameraCharacteristics(id);
        check(Integer.valueOf(facing).equals(metadata.get(CameraCharacteristics.LENS_FACING)),
                "Incorrect facing for " + id);
        Size jpegSize = Arrays.stream(metadata.get(
                CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
                .getOutputSizes(ImageFormat.JPEG))
                .max(Comparator.comparingLong(size -> (long) size.getWidth() * size.getHeight()))
                .orElseThrow();
        CompletableFuture<CameraDevice> opened = new CompletableFuture<>();
        CompletableFuture<Void> closed = new CompletableFuture<>();
        manager.openCamera(id, new CameraDevice.StateCallback() {
            @Override
            public void onOpened(CameraDevice camera) {
                if (!opened.complete(camera)) camera.close();
            }

            @Override
            public void onDisconnected(CameraDevice camera) {
                camera.close();
                opened.completeExceptionally(new AssertionError("Disconnected " + id));
            }

            @Override
            public void onError(CameraDevice camera, int error) {
                camera.close();
                opened.completeExceptionally(new AssertionError("Open " + id + " error " + error));
            }

            @Override
            public void onClosed(CameraDevice camera) {
                closed.complete(null);
            }
        }, handler);
        CameraDevice camera;
        try {
            camera = await(opened);
        } catch (Exception error) {
            opened.cancel(false);
            throw error;
        }
        try (camera) {
            checkYuv(camera);
            checkStill(camera, activity, preview, jpegSize);
            if (video) checkVideo(camera, preview, activity.getCacheDir());
        }
        await(closed);
        report.append("PASS ").append(id).append(" YUV, SurfaceTexture, ")
                .append(jpegSize).append(" JPEG, abort and close");
        if (video) report.append(", video");
        report.append('\n');
    }

    private void checkYuv(CameraDevice camera) throws Exception {
        CompletableFuture<Long> imageTimestamp = new CompletableFuture<>();
        try (ImageReader reader = ImageReader.newInstance(640, 480, ImageFormat.YUV_420_888, 3);
                CameraCaptureSession session = configure(camera, List.of(reader.getSurface()))) {
            reader.setOnImageAvailableListener(source -> {
                try (Image image = source.acquireNextImage()) {
                    if (image == null || imageTimestamp.isDone()) return;
                    check(image.getPlanes().length == 3, "Expected three YUV planes");
                    ByteBuffer y = image.getPlanes()[0].getBuffer();
                    check(y.remaining() >= 640 * 480, "Y plane is too short");
                    imageTimestamp.complete(image.getTimestamp());
                } catch (RuntimeException | AssertionError error) {
                    imageTimestamp.completeExceptionally(error);
                }
            }, handler);
            long timestamp = await(capture(camera, session, CameraDevice.TEMPLATE_PREVIEW,
                    reader.getSurface()));
            check(timestamp > 0 && timestamp == await(imageTimestamp), "YUV timestamp mismatch");
        }
    }

    private void checkStill(CameraDevice camera, PreviewActivity activity, Surface preview,
            Size size) throws Exception {
        CompletableFuture<Long> imageTimestamp = new CompletableFuture<>();
        try (ImageReader reader = ImageReader.newInstance(size.getWidth(), size.getHeight(),
                    ImageFormat.JPEG, 2);
                CameraCaptureSession session = configure(camera, List.of(preview, reader.getSurface()))) {
            int before = activity.displayedFrames.get();
            repeat(camera, session, CameraDevice.TEMPLATE_PREVIEW, preview);
            waitForPreview(activity, before);
            reader.setOnImageAvailableListener(source -> {
                try (Image image = source.acquireNextImage()) {
                    if (image == null) return;
                    ByteBuffer plane = image.getPlanes()[0].getBuffer();
                    byte[] bytes = new byte[plane.remaining()];
                    plane.get(bytes);
                    Bitmap bitmap = BitmapFactory.decodeByteArray(bytes, 0, bytes.length);
                    check(bitmap != null, "JPEG decode failed");
                    try {
                        check(bitmap.getWidth() == size.getWidth()
                                        && bitmap.getHeight() == size.getHeight(),
                                "Unexpected JPEG dimensions");
                    } finally {
                        bitmap.recycle();
                    }
                    File file = new File(activity.getCacheDir(), "camera-" + camera.getId() + ".jpg");
                    try (FileOutputStream stream = new FileOutputStream(file)) {
                        stream.write(bytes);
                    }
                    imageTimestamp.complete(image.getTimestamp());
                } catch (Exception | AssertionError error) {
                    imageTimestamp.completeExceptionally(error);
                }
            }, handler);
            long timestamp = await(capture(camera, session, CameraDevice.TEMPLATE_STILL_CAPTURE,
                    preview, reader.getSurface()));
            check(timestamp > 0 && timestamp == await(imageTimestamp), "JPEG timestamp mismatch");
            session.stopRepeating();
            session.abortCaptures();
            before = activity.displayedFrames.get();
            repeat(camera, session, CameraDevice.TEMPLATE_PREVIEW, preview);
            waitForPreview(activity, before);
            session.stopRepeating();
        }
    }

    private void checkVideo(CameraDevice camera, Surface preview, File cache) throws Exception {
        File file = new File(cache, "camera-" + camera.getId() + ".mp4");
        MediaRecorder recorder = new MediaRecorder(getTargetContext());
        try {
            recorder.setVideoSource(MediaRecorder.VideoSource.SURFACE);
            recorder.setOutputFormat(MediaRecorder.OutputFormat.MPEG_4);
            recorder.setVideoEncoder(MediaRecorder.VideoEncoder.H264);
            recorder.setVideoSize(640, 480);
            recorder.setVideoFrameRate(30);
            recorder.setVideoEncodingBitRate(2_000_000);
            recorder.setOutputFile(file);
            recorder.prepare();
            Surface encoder = recorder.getSurface();
            try (CameraCaptureSession session = configure(camera, List.of(preview, encoder))) {
                recorder.start();
                repeat(camera, session, CameraDevice.TEMPLATE_RECORD, preview, encoder);
                Thread.sleep(2000);
                session.stopRepeating();
                recorder.stop();
            } finally {
                encoder.release();
            }
        } finally {
            recorder.release();
        }
        MediaExtractor extractor = new MediaExtractor();
        try {
            extractor.setDataSource(file.getAbsolutePath());
            check(extractor.getTrackCount() == 1, "Expected a video-only MP4");
            check("video/avc".equals(extractor.getTrackFormat(0).getString(MediaFormat.KEY_MIME)),
                    "Expected AVC video");
            extractor.selectTrack(0);
            check(extractor.getSampleSize() > 0 && extractor.advance()
                    && extractor.getSampleSize() > 0, "Expected multiple video samples");
        } finally {
            extractor.release();
        }
    }

    private CameraCaptureSession configure(CameraDevice camera, List<Surface> surfaces)
            throws Exception {
        CompletableFuture<CameraCaptureSession> configured = new CompletableFuture<>();
        camera.createCaptureSession(surfaces, new CameraCaptureSession.StateCallback() {
            @Override
            public void onConfigured(CameraCaptureSession session) {
                if (!configured.complete(session)) session.close();
            }

            @Override
            public void onConfigureFailed(CameraCaptureSession session) {
                session.close();
                configured.completeExceptionally(new AssertionError("Configure " + camera.getId()));
            }
        }, handler);
        try {
            return await(configured);
        } catch (Exception error) {
            configured.cancel(false);
            throw error;
        }
    }

    private CompletableFuture<Long> capture(CameraDevice camera, CameraCaptureSession session,
            int template, Surface... surfaces) throws Exception {
        CompletableFuture<Long> timestamp = new CompletableFuture<>();
        session.capture(request(camera, template, surfaces),
                new CameraCaptureSession.CaptureCallback() {
                    @Override
                    public void onCaptureCompleted(CameraCaptureSession session,
                            CaptureRequest request, TotalCaptureResult result) {
                        Long value = result.get(CaptureResult.SENSOR_TIMESTAMP);
                        if (value == null) {
                            timestamp.completeExceptionally(new AssertionError("Missing timestamp"));
                        } else {
                            timestamp.complete(value);
                        }
                    }

                    @Override
                    public void onCaptureFailed(CameraCaptureSession session,
                            CaptureRequest request, CaptureFailure failure) {
                        timestamp.completeExceptionally(
                                new AssertionError("Capture failed: " + failure.getReason()));
                    }
                }, handler);
        return timestamp;
    }

    private void repeat(CameraDevice camera, CameraCaptureSession session, int template,
            Surface... surfaces) throws Exception {
        session.setRepeatingRequest(request(camera, template, surfaces), null, handler);
    }

    private CaptureRequest request(CameraDevice camera, int template, Surface... surfaces)
            throws Exception {
        CaptureRequest.Builder request = camera.createCaptureRequest(template);
        for (Surface surface : surfaces) request.addTarget(surface);
        return request.build();
    }

    private static void waitForPreview(PreviewActivity activity, int before) throws Exception {
        AtomicInteger frames = activity.displayedFrames;
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(TIMEOUT_SECONDS);
        while (frames.get() < before + 3 && System.nanoTime() < deadline) {
            Thread.sleep(50);
        }
        check(frames.get() >= before + 3, "Preview did not display three frames");
    }

    private static <T> T await(CompletableFuture<T> future) throws Exception {
        return future.get(TIMEOUT_SECONDS, TimeUnit.SECONDS);
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }
}
