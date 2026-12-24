package org.ztos.links;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import java.io.File;

/**
 * A file from ztOS's Files app, opened in an Android app. The ztOS side has
 * put a copy in this app's files/view folder (see Files) and starts this with
 *     --es name NAME --es type MIME --es token TOKEN
 * the token being the one the link app shares with the ztOS side, so that no
 * other Android app can have files given out through it. Android's chooser
 * comes when more than one app opens the type.
 */
public final class View extends Activity {
    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        Intent in = getIntent();
        String name = in == null ? null : in.getStringExtra("name");
        String type = in == null ? null : in.getStringExtra("type");
        String token = in == null ? null : in.getStringExtra("token");
        if (name != null && type != null && BuildConfig.TOKEN.equals(token) && !name.contains("/")
                && !name.startsWith(".") && new File(Files.folder(this), name).isFile()) {
            Intent view = new Intent(Intent.ACTION_VIEW);
            view.setDataAndType(new Uri.Builder().scheme("content").authority(Files.AUTHORITY)
                .appendPath(name).build(), type);
            view.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_GRANT_READ_URI_PERMISSION
                | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            try {
                startActivity(view);
            } catch (RuntimeException ignored) {
                // no app for it: the ztOS side asked Android first, and says so
            }
        }
        finish();
    }
}
