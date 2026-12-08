import java.io.BufferedReader;
import java.io.FileReader;
import java.lang.reflect.Constructor;
import java.lang.reflect.Method;

/**
 * UmiFodLight — Pure white optical FOD illumination spot + calibrated HBM dim layer
 * for Xiaomi Mi 10 (umi), with native POWER_MODE_DOZE screen-off/AOD illumination
 * (no KEY_WAKEUP / lockscreen flash).
 *
 * FIFO commands (/data/local/tmp/umi-fod-light.fifo):
 *   "1" : Normal ON-screen FOD light + calibrated dim layer ON
 *   "0" : Normal FOD light OFF (leave display power mode untouched)
 *   "D" : Screen-off / DOZE FOD light ON (switch display to POWER_MODE_DOZE + show white circle)
 *   "d" : Screen-off / DOZE FOD light OFF -> restore POWER_MODE_DOZE_SUSPEND
 *   "o" : Screen-off FOD light OFF -> restore POWER_MODE_OFF
 */
public class UmiFodLight {
    private static final int SCREEN_W = 1080;
    private static final int SCREEN_H = 2340;
    private static final int FOD_X = 441;
    private static final int FOD_Y = 1808;
    private static final int FOD_SIZE = 197;
    private static final int FOD_COLOR = 0xFFFFFFFF;
    private static final int FOD_LAYER = Integer.MAX_VALUE;
    private static final int DIM_LAYER = Integer.MAX_VALUE - 1;
    private static final int POWER_MODE_OFF = 0;
    private static final int POWER_MODE_DOZE = 1;
    private static final int POWER_MODE_NORMAL = 2;
    private static final int POWER_MODE_DOZE_SUSPEND = 3;
    private static final String FIFO_PATH = "/data/local/tmp/umi-fod-light.fifo";
    private static final String ACK_FIFO_PATH = "/data/local/tmp/umi-fod-ack.fifo";
    private static final String BL_PATH = "/sys/class/backlight/panel0-backlight/brightness";

    private static Object sDisplayToken = null;
    private static Method sSetDisplayPowerMode = null;
    private static Object sSfComposer = null;
    private static Method sSfSetPowerMode = null;

    private static void initDisplayPowerControl(Class<?> scClass) {
        try {
            Class<?> smClass = Class.forName("android.os.ServiceManager");
            Class<?> ibinderClass = Class.forName("android.os.IBinder");
            Class<?> parcelClass = Class.forName("android.os.Parcel");
            Method getSvc = smClass.getMethod("getService", String.class);
            Object sfBinder = getSvc.invoke(null, "SurfaceFlingerAIDL");
            if (sfBinder != null) {
                Method obtain = parcelClass.getMethod("obtain");
                Method recycle = parcelClass.getMethod("recycle");
                Method writeIface = parcelClass.getMethod("writeInterfaceToken", String.class);
                Method writeLong = parcelClass.getMethod("writeLong", long.class);
                Method readExc = parcelClass.getMethod("readException");
                Method readBinder = parcelClass.getMethod("readStrongBinder");
                Method transact = ibinderClass.getMethod("transact",
                        int.class, parcelClass, parcelClass, int.class);

                Object data = obtain.invoke(null);
                Object reply = obtain.invoke(null);
                try {
                    writeIface.invoke(data, "android.gui.ISurfaceComposer");
                    writeLong.invoke(data, 0L);
                    /* Transaction 7 = getPhysicalDisplayToken(long physicalDisplayId) */
                    transact.invoke(sfBinder, 7, data, reply, 0);
                    readExc.invoke(reply);
                    sDisplayToken = readBinder.invoke(reply);
                } finally {
                    recycle.invoke(data);
                    recycle.invoke(reply);
                }
            }
        } catch (Exception e) {
            System.out.println("SurfaceFlingerAIDL init: " + e);
        }

        try {
            sSetDisplayPowerMode = scClass.getMethod("setDisplayPowerMode",
                    Class.forName("android.os.IBinder"), int.class);
        } catch (Exception ignored) {}

        System.out.println("DisplayPowerControl: token=" + (sDisplayToken != null)
                + " scPower=" + (sSetDisplayPowerMode != null));
        System.out.flush();
    }

    private static void setPowerMode(int mode) {
        if (sDisplayToken == null)
            return;
        try {
            if (sSfComposer != null && sSfSetPowerMode != null) {
                sSfSetPowerMode.invoke(sSfComposer, sDisplayToken, mode);
                return;
            }
            if (sSetDisplayPowerMode != null) {
                sSetDisplayPowerMode.invoke(null, sDisplayToken, mode);
            }
        } catch (Exception e) {
            System.out.println("setPowerMode(" + mode + ") failed: " + e);
            System.out.flush();
        }
    }

    private static float calcDimAlpha() {
        int raw = 1024;
        try (BufferedReader br = new BufferedReader(new FileReader(BL_PATH))) {
            String s = br.readLine();
            if (s != null)
                raw = Integer.parseInt(s.trim());
        } catch (Exception ignored) {}
        double level;
        if (raw <= 500) {
            level = 30.0;
        } else {
            double num = Math.min(raw - 500, 1463);
            level = 30.0 + (num * num) * (2047.0 - 30.0) / (1463.0 * 1463.0);
        }
        double ratio = Math.max(0.005, Math.min(1.0, level / 3000.0));
        double alpha = 1.0 - Math.pow(ratio, 1.0 / 2.2);
        return (float) Math.max(0.14, Math.min(0.88, alpha));
    }

    public static void main(String[] args) throws Exception {
        Class<?> scClass = Class.forName("android.view.SurfaceControl");
        Class<?> builderClass = Class.forName("android.view.SurfaceControl$Builder");
        Class<?> txClass = Class.forName("android.view.SurfaceControl$Transaction");
        Class<?> surfaceClass = Class.forName("android.view.Surface");
        Class<?> canvasClass = Class.forName("android.graphics.Canvas");
        Class<?> paintClass = Class.forName("android.graphics.Paint");
        Class<?> rectClass = Class.forName("android.graphics.Rect");
        Class<?> pdModeClass = Class.forName("android.graphics.PorterDuff$Mode");
        Constructor<?> surfaceCtor = surfaceClass.getConstructor(scClass);
        Object clearMode = Enum.valueOf((Class<Enum>) pdModeClass, "CLEAR");

        initDisplayPowerControl(scClass);

        Object dimBuilder = builderClass.getDeclaredConstructor().newInstance();
        builderClass.getMethod("setName", String.class).invoke(dimBuilder, "UmiFodDim");
        builderClass.getMethod("setBufferSize", int.class, int.class).invoke(dimBuilder, 4, 4);
        builderClass.getMethod("setFormat", int.class).invoke(dimBuilder, 1);
        Object dimSc = builderClass.getMethod("build").invoke(dimBuilder);

        Object dimSurface = surfaceCtor.newInstance(dimSc);
        Object dimCanvas = surfaceClass.getMethod("lockCanvas", rectClass).invoke(dimSurface, new Object[]{null});
        canvasClass.getMethod("drawColor", int.class).invoke(dimCanvas, 0xFF000000);
        surfaceClass.getMethod("unlockCanvasAndPost", canvasClass).invoke(dimSurface, dimCanvas);

        Object builder = builderClass.getDeclaredConstructor().newInstance();
        builderClass.getMethod("setName", String.class).invoke(builder, "UmiFodLight");
        builderClass.getMethod("setBufferSize", int.class, int.class).invoke(builder, FOD_SIZE, FOD_SIZE);
        builderClass.getMethod("setFormat", int.class).invoke(builder, 1);
        Object sc = builderClass.getMethod("build").invoke(builder);

        Object surface = surfaceCtor.newInstance(sc);
        Object canvas = surfaceClass.getMethod("lockCanvas", rectClass).invoke(surface, new Object[]{null});
        canvasClass.getMethod("drawColor", int.class, pdModeClass).invoke(canvas, 0, clearMode);

        Object paint = paintClass.getDeclaredConstructor().newInstance();
        paintClass.getMethod("setAntiAlias", boolean.class).invoke(paint, true);
        paintClass.getMethod("setColor", int.class).invoke(paint, FOD_COLOR);
        float r = FOD_SIZE / 2.0f;
        canvasClass.getMethod("drawCircle", float.class, float.class, float.class, paintClass)
                .invoke(canvas, r, r, r - 1.0f, paint);
        surfaceClass.getMethod("unlockCanvasAndPost", canvasClass).invoke(surface, canvas);

        Method txSetPos = txClass.getMethod("setPosition", scClass, float.class, float.class);
        Method txSetMatrix = txClass.getMethod("setMatrix", scClass, float.class, float.class, float.class, float.class);
        Method txSetLayer = txClass.getMethod("setLayer", scClass, int.class);
        Method txSetAlpha = txClass.getMethod("setAlpha", scClass, float.class);
        Method txShow = txClass.getMethod("show", scClass);
        Method txHide = txClass.getMethod("hide", scClass);
        Method txApply = txClass.getMethod("apply");
        Method txApplySync = null;
        try {
            txApplySync = txClass.getMethod("apply", boolean.class);
        } catch (NoSuchMethodException ignored) {}

        Object initTx = txClass.getDeclaredConstructor().newInstance();
        txSetPos.invoke(initTx, dimSc, 0.0f, 0.0f);
        txSetMatrix.invoke(initTx, dimSc, SCREEN_W / 4.0f, 0.0f, 0.0f, SCREEN_H / 4.0f);
        txSetLayer.invoke(initTx, dimSc, DIM_LAYER);
        txSetAlpha.invoke(initTx, dimSc, 0.40f);
        txHide.invoke(initTx, dimSc);

        txSetPos.invoke(initTx, sc, (float) FOD_X, (float) FOD_Y);
        txSetLayer.invoke(initTx, sc, FOD_LAYER);
        txSetAlpha.invoke(initTx, sc, 1.0f);
        txHide.invoke(initTx, sc);
        txApply.invoke(initTx);

        System.out.println("UmiFodLight + UmiFodDim ready");
        System.out.flush();

        while (true) {
            try (BufferedReader br = new BufferedReader(new FileReader(FIFO_PATH))) {
                String line;
                while ((line = br.readLine()) != null) {
                    if (line.isEmpty())
                        continue;
                    char cmd = line.charAt(0);
                    boolean isOn = (cmd == '1' || cmd == 'D');
                    if (cmd == 'D') {
                        /* Wake SurfaceFlinger compositor into POWER_MODE_NORMAL and post a fresh
                         * buffer so hwc3-drm flushes a real DRM atomic commit to the CMD-mode OLED. */
                        setPowerMode(POWER_MODE_NORMAL);
                        try {
                            Object c2 = surfaceClass.getMethod("lockCanvas", rectClass).invoke(surface, new Object[]{null});
                            canvasClass.getMethod("drawColor", int.class, pdModeClass).invoke(c2, 0, clearMode);
                            canvasClass.getMethod("drawCircle", float.class, float.class, float.class, paintClass)
                                    .invoke(c2, r, r, r - 1.0f, paint);
                            surfaceClass.getMethod("unlockCanvasAndPost", canvasClass).invoke(surface, c2);
                        } catch (Exception ignored) {}
                    }
                    Object tx = txClass.getDeclaredConstructor().newInstance();
                    if (isOn) {
                        txSetLayer.invoke(tx, dimSc, DIM_LAYER);
                        txSetAlpha.invoke(tx, dimSc, cmd == 'D' ? 0.98f : calcDimAlpha());
                        txShow.invoke(tx, dimSc);
                        txSetLayer.invoke(tx, sc, FOD_LAYER);
                        txShow.invoke(tx, sc);
                    } else {
                        txHide.invoke(tx, sc);
                        txHide.invoke(tx, dimSc);
                    }
                    if (txApplySync != null)
                        txApplySync.invoke(tx, true);
                    else
                        txApply.invoke(tx);

                    if (cmd == 'd') {
                        setPowerMode(POWER_MODE_DOZE_SUSPEND);
                    } else if (cmd == 'o') {
                        setPowerMode(POWER_MODE_OFF);
                    }
                    if (cmd == 'D' || cmd == 'd' || cmd == 'o') {
                        System.out.println("cmd=" + cmd + " done");
                        System.out.flush();
                    }

                    try (java.io.FileOutputStream ack = new java.io.FileOutputStream(ACK_FIFO_PATH)) {
                        ack.write(isOn ? '1' : '0');
                        ack.flush();
                    } catch (Exception ignored) {}
                }
            } catch (Exception e) {
                Thread.sleep(200);
            }
        }
    }
}
