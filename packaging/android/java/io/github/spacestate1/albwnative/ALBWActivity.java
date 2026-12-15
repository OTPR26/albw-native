package io.github.spacestate1.albwnative;

import android.content.Intent;
import android.os.Build;
import android.os.Bundle;
import android.view.Display;
import android.view.Surface;
import org.libsdl.app.SDLActivity;

/* SDL's activity with these additions:
 *  - the native code it loads and starts is libalbwboot.so (packaging/android/boot.c), which loads the
 *    game (libmain.so) at its fixed address;
 *  - albwRestart (menu: File > Reset game, native/platform/platform.c): RestartActivity, in a process
 *    of its own, ends this process and starts the game again;
 *  - the bottom screen on a second display (SecondScreen; native/platform/screen2.c): the game calls
 *    albwSecondScreen with layout.cfg's mode after registering the two natives below (libmain.so is not
 *    loaded by Java, so they cannot be found by name). Only integers cross: the game is hard-float.
 *  - started on a built-in second display (a dual-screen device's launcher on its bottom panel, the
 *    AYN Thor): moved to the main display once, through RestartActivity, so the bottom panel is free
 *    for the bottom screen. */
public class ALBWActivity extends SDLActivity {
    private SecondScreen second;
    private TextureFolder textures;

    public void albwChooseTextures() { textures.choose(); }
    public int albwPrepareTextures() { return textures.prepare(); }
    public int albwOpenTexture(String name) { return textures.open(name); }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        if (request != TextureFolder.REQUEST) {
            super.onActivityResult(request, result, data);
            return;
        }
        if (result == RESULT_OK && data != null && data.getData() != null)
            textures.select(data.getData());
    }

    static native void albwBottomSurface(Surface surface);
    static native void albwBottomTouch(int down, int x, int y, int w, int h);

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "albwboot" };
    }

    @Override
    protected void onCreate(Bundle state) {
        textures = new TextureFolder(this);
        super.onCreate(state);
        if (Build.VERSION.SDK_INT >= 30) {
            Display d = getDisplay();
            if (d != null && d.getDisplayId() != Display.DEFAULT_DISPLAY && SecondScreen.builtIn(d)
                    && !getIntent().getBooleanExtra(RestartActivity.EXTRA_ON_MAIN, false)) {
                Intent i = new Intent(this, RestartActivity.class);
                i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                i.putExtra("pid", android.os.Process.myPid());
                i.putExtra(RestartActivity.EXTRA_TO_MAIN, true);
                startActivity(i);
            }
        }
    }

    @Override
    protected void onDestroy() {
        if (second != null) second.close();
        second = null;
        super.onDestroy();
    }

    public void albwRestart() {
        Intent i = new Intent(this, RestartActivity.class);
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        i.putExtra("pid", android.os.Process.myPid());
        startActivity(i);
    }

    /* the game thread: layout.cfg second_screen (0 off, 1 on, 2 auto) */
    public void albwSecondScreen(int mode) {
        if (second == null) second = new SecondScreen(this);
        second.setMode(mode);
    }
}
