import java.io.BufferedReader;
import java.io.FileReader;
import java.lang.reflect.Constructor;
import java.lang.reflect.Method;

/**
 * UmiFodLight — Pure white optical FOD illumination spot + calibrated HBM dim layer
 * for Xiaomi Mi 10 (umi).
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
    private static final String FIFO_PATH = "/data/local/tmp/umi-fod-light.fifo";
    private static final String BL_PATH = "/sys/class/backlight/panel0-backlight/brightness";

    private static float calcDimAlpha() {
        int raw = 1024;
        try (BufferedReader br = new BufferedReader(new FileReader(BL_PATH))) {
            String s = br.readLine();
            if (s != null)
                raw = Integer.parseInt(s.trim());
        } catch (Exception ignored) {}
        if (raw >= 1963)
            return 0.10f;
        if (raw <= 500)
            return 0.88f;
        return 0.10f + 0.78f * (1963.0f - raw) / 1463.0f;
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
                    Object tx = txClass.getDeclaredConstructor().newInstance();
                    if (line.startsWith("1")) {
                        txSetLayer.invoke(tx, dimSc, DIM_LAYER);
                        txSetAlpha.invoke(tx, dimSc, calcDimAlpha());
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
                }
            } catch (Exception e) {
                Thread.sleep(200);
            }
        }
    }
}
