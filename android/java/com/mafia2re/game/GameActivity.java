package com.mafia2re.game;

import android.content.Context;
import android.os.Bundle;
import android.system.ErrnoException;
import android.system.Os;
import android.view.ViewGroup;
import android.view.Gravity;
import android.util.TypedValue;
import android.widget.FrameLayout;
import android.widget.TextView;
import android.widget.Toast;
import android.view.WindowManager;

import java.io.BufferedReader;
import java.io.FileReader;
import java.io.IOException;
import java.util.Arrays;
import java.util.List;

import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLSurface;

/** SDL's activity running the native port (libmain.so: the recompiled engine and its platform layer). */
public class GameActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        boolean v80 = new java.io.File(getApplicationInfo().nativeLibraryDir, "libmain_v80.so").exists();
        String dxvk = vulkan11Only() ? "dxvk_d3d9_19" : "dxvk_d3d9";
        if (!modernCpu() && v80) return new String[] {"SDL2", dxvk, "main_v80"};
        return new String[] {"SDL2", dxvk, "main"};
    }

    /**
     * DXVK 2.x needs Vulkan 1.3. Where the system driver has less (older Mali, PowerVR) the APK's libdxvk_d3d9_19.so
     * (DXVK 1.9.2, Vulkan 1.1, soname libdxvk_d3d9.so, so libmain links to it) is loaded instead. Not on Adreno, where
     * the bundled Turnip brings Vulkan 1.3, nor with the user's own driver (PanVK, Turnip) from the launcher.
     */
    private boolean vulkan11Only() {
        if (!new java.io.File(getApplicationInfo().nativeLibraryDir, "libdxvk_d3d9_19.so").exists()) return false;
        // mafia2re.ini (gear menu → System → DXVK): 0/auto (default), 19 or 1.9, 2
        String forced = iniValue("dxvk_version");
        if (forced.equals("2")) return false;
        // Adreno with Turnip (the bundled one or the user's): DXVK 2 always works there, and 1.9 on Turnip gave a black
        // screen (#71); only with Qualcomm's own driver (vulkan_driver = system) is the choice kept.
        if (new java.io.File("/dev/kgsl-3d0").exists() && !iniValue("vulkan_driver").equals("system")) return false;
        // vulkan_driver.cpp leaves dxvk19_auto where ARM's driver is r38 or older (DXVK 2.x draws garbage there)
        java.io.File ext = getExternalFilesDir(null);
        boolean oldArm = ext != null && new java.io.File(ext, "dxvk19_auto").exists();
        if (!forced.equals("19") && !forced.equals("1.9") && !(oldArm && Os.getenv("MAFIA2RE_CUSTOM_DRIVER") == null)) {
            if (new java.io.File("/dev/kgsl-3d0").exists() || Os.getenv("MAFIA2RE_CUSTOM_DRIVER") != null) return false;
            android.content.pm.PackageManager pm = getPackageManager();
            // 0x403000 = Vulkan 1.3; a phone without the feature at all has no Vulkan the game could use anyway
            if (!pm.hasSystemFeature(android.content.pm.PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, 0x401000)
                    || pm.hasSystemFeature(android.content.pm.PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, 0x403000)) {
                return false;
            }
        }
        try {
            Os.setenv("MAFIA2RE_DXVK19", "1", true);
        } catch (ErrnoException e) {
            return false;
        }
        return true;
    }

    /**
     * libmain.so is built for ARMv8.2 with RCpc (LDAPR keeps the emulated x86 memory ordering cheap) and LSE atomics;
     * older cores (Cortex-A53/A73, e.g. Snapdragon 6xx) get libmain_v80.so, built for ARMv8.0. Every core must have
     * both features: big.LITTLE phones list each core's features separately.
     */
    private static boolean modernCpu() {
        int cores = 0;
        try (BufferedReader r = new BufferedReader(new FileReader("/proc/cpuinfo"))) {
            for (String line; (line = r.readLine()) != null;) {
                if (!line.startsWith("Features")) continue;
                List<String> features = Arrays.asList(line.substring(line.indexOf(':') + 1).trim().split("\\s+"));
                if (!features.contains("atomics") || !features.contains("lrcpc")) return false;
                ++cores;
            }
        } catch (IOException e) {
            return false;
        }
        return cores > 0;
    }

    /** A value from mafia2re.ini (the native side reads the same file), "" when unset. */
    private String iniValue(String key) { return iniValue(this, key); }

    static String iniValue(android.content.Context ctx, String key) {
        java.io.File dir = ctx.getExternalFilesDir(null);
        if (dir == null) return "";
        try (BufferedReader r = new BufferedReader(new FileReader(new java.io.File(dir, "mafia2re.ini")))) {
            for (String line; (line = r.readLine()) != null;) {
                line = line.split("[#;]", 2)[0];
                int eq = line.indexOf('=');
                if (eq > 0 && line.substring(0, eq).trim().equals(key)) return line.substring(eq + 1).trim();
            }
        } catch (IOException e) {
            // no ini: defaults
        }
        return "";
    }

    private static final int PICK_DRIVER = 7;
    private TouchControls controls;

    /** The user's Vulkan driver in Android/data/<package>/files/driver/ (SetupActivity installs it), or null. */
    java.io.File customDriver() {
        java.io.File base = getExternalFilesDir(null);
        java.io.File[] found = base == null ? null
                : new java.io.File(base, "driver").listFiles((d, name) -> name.endsWith(".so"));
        return found == null || found.length == 0 ? null : found[0];
    }

    /** Settings panel: a custom GPU driver (PanVK for Mali, a Turnip build) as a .so or a driver pack .zip holding one. */
    void pickDriver() {
        android.content.Intent i = new android.content.Intent(android.content.Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(android.content.Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        try {
            startActivityForResult(i, PICK_DRIVER);
        } catch (android.content.ActivityNotFoundException e) {
            Toast.makeText(this, "No file picker on this phone", Toast.LENGTH_LONG).show();
        }
    }

    @Override
    protected void onActivityResult(int request, int result, android.content.Intent data) {
        super.onActivityResult(request, result, data);
        if (request != PICK_DRIVER || result != RESULT_OK || data == null || data.getData() == null) return;
        java.io.File dir = new java.io.File(getExternalFilesDir(null), "driver");
        dir.mkdirs();
        java.io.File dest = new java.io.File(dir, "custom.so"), tmp = new java.io.File(dir, "custom.tmp");
        boolean ok = false;
        try (java.io.InputStream raw = getContentResolver().openInputStream(data.getData());
             java.io.BufferedInputStream in = new java.io.BufferedInputStream(raw)) {
            in.mark(4);
            byte[] magic = new byte[4];
            int n = in.read(magic);
            in.reset();
            java.io.InputStream src = in;
            if (n == 4 && magic[0] == 'P' && magic[1] == 'K') {  // a zip: its first .so
                java.util.zip.ZipInputStream zip = new java.util.zip.ZipInputStream(in);
                java.util.zip.ZipEntry e;
                while ((e = zip.getNextEntry()) != null && !(e.getName().endsWith(".so") && !e.isDirectory())) {}
                src = e == null ? null : zip;
            } else if (!(n == 4 && magic[0] == 0x7f && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F')) {
                src = null;
            }
            if (src != null) {
                try (java.io.OutputStream out = new java.io.FileOutputStream(tmp)) {
                    byte[] buf = new byte[1 << 16];
                    for (int k; (k = src.read(buf)) > 0;) out.write(buf, 0, k);
                }
                java.io.File old = customDriver();
                if (old != null) old.delete();
                ok = tmp.renameTo(dest);
            }
        } catch (IOException | SecurityException e) {
            ok = false;
        }
        tmp.delete();
        if (ok && controls != null) controls.driverChanged();
        Toast.makeText(this, ok ? "GPU driver installed: restart the game to use it"
                : "Not a Vulkan driver (.so) or a .zip with one", Toast.LENGTH_LONG).show();
    }

    @Override
    protected SDLSurface createSDLSurface(Context context) {
        return new GameSurface(context);
    }

    /**
     * The engine runs once per process: a new start of the game gets a fresh process. SDL's onDestroy waits on the UI
     * thread for the game thread to return, which the engine's shutdown can make long enough for an ANR, so a
     * finishing activity ends the process before that.
     */
    @Override
    protected void onDestroy() {
        if (isFinishing()) android.os.Process.killProcess(android.os.Process.myPid());
        super.onDestroy();
    }

    /**
     * Presents wait for the display (FIFO). On a 90 Hz screen a frame then shows for 2 or 3 refreshes (22 or 33 ms)
     * by turns, which judders even at a fair frame rate, and 60 fps cannot be even there. The game's window asks for the
     * 60 Hz mode (60 and 30 fps are whole refreshes); with the 45 fps limit it asks for 90 Hz (45 is every second one).
     */
    private void pickRefreshRate() {
        android.view.Display display = getWindowManager().getDefaultDisplay();
        if (display == null) return;
        // the settings panel stores the index of the choice: Нет, 30, 45, 60
        int limitIndex = getSharedPreferences("controls", Context.MODE_PRIVATE).getInt("fps_limit", 0);
        float want = limitIndex == 2 ? 90f : 60f;
        android.view.Display.Mode current = display.getMode();
        android.view.Display.Mode best = null;
        for (android.view.Display.Mode m : display.getSupportedModes()) {
            if (m.getPhysicalWidth() != current.getPhysicalWidth() || m.getPhysicalHeight() != current.getPhysicalHeight()) continue;
            if (best == null || Math.abs(m.getRefreshRate() - want) < Math.abs(best.getRefreshRate() - want)) best = m;
        }
        if (best == null) return;
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.preferredDisplayModeId = best.getModeId();
        getWindow().setAttributes(lp);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        // The native side loads the bundled Vulkan driver (Turnip, on Adreno) from the extracted libraries.
        try {
            Os.setenv("MAFIA2RE_NATIVE_LIB_DIR", getApplicationInfo().nativeLibraryDir, true);
            Os.setenv("MAFIA2RE_CREDIT", SetupActivity.CREDIT, true);
            java.io.File files = getExternalFilesDir(null);
            if (files != null) Os.setenv("MAFIA2RE_DATA_DIR", files.getAbsolutePath(), true);
        } catch (ErrnoException ignored) {
            // the system Vulkan driver is used
        }
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);  // no dimming while playing
        pickRefreshRate();
        // On-screen controls above SDL's surface; they feed SDL keyboard and mouse input.
        controls = new TouchControls(this);
        addContentView(controls, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        // The author's credit: on start, and small in a corner for the whole game (it lets touches through).
        Toast.makeText(this, SetupActivity.CREDIT, Toast.LENGTH_LONG).show();
        TextView mark = new TextView(this);
        mark.setText(SetupActivity.CREDIT);
        mark.setTextSize(TypedValue.COMPLEX_UNIT_SP, 8);
        mark.setTextColor(0x99ffffff);
        mark.setShadowLayer(3, 1, 1, 0xcc000000);
        mark.setClickable(false);
        mark.setFocusable(false);
        int pad = (int) (6 * getResources().getDisplayMetrics().density);
        mark.setPadding(pad, pad, pad, pad);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        addContentView(mark, lp);
    }

    @Override
    public void onBackPressed() {
        // the game's own menu / back, instead of leaving the app
        org.libsdl.app.SDLActivity.onNativeKeyDown(android.view.KeyEvent.KEYCODE_ESCAPE);
        org.libsdl.app.SDLActivity.onNativeKeyUp(android.view.KeyEvent.KEYCODE_ESCAPE);
    }
}
