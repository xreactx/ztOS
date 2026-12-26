package org.ztos.links;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import java.io.File;

/**
 * A file from ztOS's Files app, opened in an Android app. The ztOS side has
 * put a copy in this app's files/view folder (see Files) and starts this with
 *     --es name NAME --es type MIME --es token TOKEN [--es action send [--es package PACKAGE]]
 * the token being the one the link app shares with the ztOS side, so that no
 * other Android app can have files given out through it. Android's chooser
 * comes when more than one app opens the type. With action "send" it is
 * shared instead (Android's share sheet), or with a package, straight to
 * that app (ztOS's own share list, ztshare, chose it).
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
            Uri uri = new Uri.Builder().scheme("content").authority(Files.AUTHORITY)
                .appendPath(name).build();
            Intent view;
            if ("send".equals(in.getStringExtra("action"))) {
                // Files' "share with Android app": Android's share sheet,
                // without "Save to ztOS" (it came from there), read only
                Intent send = new Intent(Intent.ACTION_SEND);
                send.setType(type);
                send.putExtra(Intent.EXTRA_STREAM, uri);
                send.setClipData(android.content.ClipData.newRawUri(name, uri));
                send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
                String to = in.getStringExtra("package");
                if (to != null && to.matches("[a-zA-Z][a-zA-Z0-9_]*(\\.[a-zA-Z0-9_]+)+")
                        && !to.equals(getPackageName())) {
                    view = send;
                    view.setPackage(to);
                    view.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                } else {
                    view = Intent.createChooser(send, null);
                    view.putExtra(Intent.EXTRA_EXCLUDE_COMPONENTS,
                        new android.content.ComponentName[] { new android.content.ComponentName(this, Share.class) });
                    view.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_GRANT_READ_URI_PERMISSION);
                }
            } else {
                view = new Intent(Intent.ACTION_VIEW);
                view.setDataAndType(uri, type);
                view.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_GRANT_READ_URI_PERMISSION
                    | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            }
            try {
                startActivity(view);
            } catch (RuntimeException ignored) {
                // no app for it: the ztOS side asked Android first, and says so
            }
        }
        finish();
    }
}
