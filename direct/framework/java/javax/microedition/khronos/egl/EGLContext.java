package javax.microedition.khronos.egl;

import com.axrb.runtime.Egl10;
import javax.microedition.khronos.opengles.GL;

public abstract class EGLContext {
    /** The only EGL. */
    public static EGL getEGL() {
        return Egl10.INSTANCE;
    }

    public abstract GL getGL();
}
