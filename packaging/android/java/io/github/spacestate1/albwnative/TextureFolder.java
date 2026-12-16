package io.github.spacestate1.albwnative;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ContentResolver;
import android.content.Intent;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import android.util.Log;
import android.widget.Toast;
import java.io.IOException;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.atomic.AtomicInteger;

/** Read Azahar's existing pack in place. Provider document IDs are opaque. */
final class TextureFolder {
    static final int REQUEST = 0x4a71;
    private static final String KEY = "textureTree";
    private static final String[] TITLES = {
        "00040000000ec400", "00040000000ec300", "00040000000ebf00", "00040000000ec200"
    };
    private final Activity activity;
    private final ContentResolver resolver;
    private final SharedPreferences prefs;
    private volatile Map<String, Uri> files;
    // Each choice and reset takes a new generation; an indexing result saves only if it is still the latest.
    private final AtomicInteger generation = new AtomicInteger();

    TextureFolder(Activity owner) {
        activity = owner;
        resolver = owner.getContentResolver();
        prefs = owner.getSharedPreferences("textures", 0);
    }

    void choose() {
        activity.runOnUiThread(() -> {
            AlertDialog.Builder dialog = new AlertDialog.Builder(activity)
                .setTitle("Azahar textures")
                .setMessage("Choose the folder containing the tex1_ PNGs, or Azahar’s load/textures folder. Changes apply after restarting the game.")
                .setPositiveButton("Choose folder", (d, w) -> {
                    Intent pick = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE)
                        .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
                    try { activity.startActivityForResult(pick, REQUEST); }
                    catch (RuntimeException ex) { message("No system folder picker available"); }
                }).setNegativeButton("Cancel", null);
            if (prefs.contains(KEY)) dialog.setNeutralButton("Use default", (d, w) -> {
                generation.incrementAndGet();
                prefs.edit().remove(KEY).apply();
                message("Default texture folder will be used after restart");
            });
            dialog.show();
        });
    }

    private void message(String text) {
        activity.runOnUiThread(() -> Toast.makeText(activity, text, Toast.LENGTH_LONG).show());
    }

    void select(Uri tree) {
        final int mine = generation.incrementAndGet();
        new Thread(() -> {
            try {
                Map<String, Uri> found = index(tree, DocumentsContract.getTreeDocumentId(tree), 0);
                if (generation.get() != mine) return;   // a later choice or "Use default" won
                if (found == null) { message("No ALBW textures found. Choose the folder containing tex1_ PNGs."); return; }
                int count = found.size() - (found.containsKey("pack.json") ? 1 : 0);
                // decide and save on the UI thread, where choices and resets also happen: no interleaving
                activity.runOnUiThread(() -> {
                    if (generation.get() != mine) return;
                    try {
                        resolver.takePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION);
                        prefs.edit().putString(KEY, tree.toString()).apply();
                        message("Found " + count + " textures. Restart the game to load them.");
                    } catch (RuntimeException ex) {
                        Log.w("ALBW", "Cannot keep texture folder access", ex);
                        message("Cannot read this folder. Choose an accessible Azahar texture folder.");
                    }
                });
            } catch (RuntimeException ex) {
                Log.w("ALBW", "Cannot select texture folder", ex);
                message("Cannot read this folder. Choose an accessible Azahar texture folder.");
            }
        }, "texture-picker").start();
    }

    // Only descend through known pack paths, never scan the entire SD card.
    private Map<String, Uri> index(Uri tree, String parent, int depth) {
        Map<String, Uri> result = new HashMap<>();
        Map<String, String> dirs = new HashMap<>();
        Uri listing = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent);
        try (Cursor c = resolver.query(listing, new String[] {Document.COLUMN_DOCUMENT_ID,
                Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE}, null, null, null)) {
            if (c == null) return null;
            while (c.moveToNext()) {
                String name = c.getString(1);
                if (name == null) continue;
                name = name.toLowerCase(Locale.ROOT);
                if (Document.MIME_TYPE_DIR.equals(c.getString(2))) dirs.put(name, c.getString(0));
                else if (name.equals("pack.json") || (name.startsWith("tex1_") && name.endsWith("_mip0.png")))
                    result.put(name, DocumentsContract.buildDocumentUriUsingTree(tree, c.getString(0)));
            }
        }
        if (result.size() > (result.containsKey("pack.json") ? 1 : 0)) return result;
        if (depth >= 4) return null;
        for (String[] group : new String[][] {TITLES, {"textures", "load", "user"}})
            for (String key : group) if (dirs.containsKey(key)) {
                Map<String, Uri> found = index(tree, dirs.get(key), depth + 1);
                if (found != null) return found;
            }
        return null;
    }

    int prepare() {
        String saved = prefs.getString(KEY, null);
        if (saved == null) return 0;
        try {
            Uri tree = Uri.parse(saved);
            files = index(tree, DocumentsContract.getTreeDocumentId(tree), 0);
            if (files != null) return files.size();
        } catch (RuntimeException ex) { Log.w("ALBW", "Texture folder unavailable", ex); }
        message("Azahar folder unavailable. Using the default texture folder.");
        return 0;
    }

    int open(String name) {
        Uri file = files == null ? null : files.get(name.toLowerCase(Locale.ROOT));
        if (file == null) return -1;
        try (ParcelFileDescriptor fd = resolver.openFileDescriptor(file, "r")) {
            return fd == null ? -1 : fd.detachFd();
        } catch (IOException | RuntimeException ex) {
            Log.w("ALBW", "Cannot read " + name, ex);
            return -1;
        }
    }
}
