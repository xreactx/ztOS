package org.ztos.links;

import android.app.Activity;
import android.content.ContentResolver;
import android.content.Intent;
import android.content.res.AssetFileDescriptor;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.webkit.MimeTypeMap;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/**
 * "Save to ztOS" in Android's share sheet: what an Android app shares goes to
 * the ztOS side (receiver.py, /save), which puts it in Downloads and says so.
 * A web link shared as text opens in ztOS's browser instead; other text is
 * saved as a text file. A small "Saving" box stays until all is sent.
 */
public final class Share extends Activity {
    private static final long MAX = 1024L * 1024 * 1024;

    private static final class Item {
        String name;
        InputStream in;
        long length = -1;
    }

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        Intent in = getIntent();
        final List<Item> items = new ArrayList<>();
        String action = in == null ? null : in.getAction();
        if (Intent.ACTION_SEND.equals(action) || Intent.ACTION_SEND_MULTIPLE.equals(action)) {
            List<Uri> uris = new ArrayList<>();
            if (Intent.ACTION_SEND_MULTIPLE.equals(action)) {
                ArrayList<Uri> list = in.getParcelableArrayListExtra(Intent.EXTRA_STREAM);
                if (list != null) uris.addAll(list);
            } else {
                Uri one = in.getParcelableExtra(Intent.EXTRA_STREAM);
                if (one != null) uris.add(one);
            }
            for (Uri uri : uris) {
                if (items.size() >= 50) break;
                Item item = open(uri, in.getType());
                if (item != null) items.add(item);
            }
            CharSequence text = in.getCharSequenceExtra(Intent.EXTRA_TEXT);
            if (uris.isEmpty() && text != null && text.length() > 0) {
                String s = text.toString().trim();
                if (s.matches("(?i)https?://\\S+") && s.length() <= 4096) {
                    startActivity(new Intent(this, Open.class).setData(Uri.parse(s))
                        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
                    finish();
                    return;
                }
                Item note = new Item();
                CharSequence subject = in.getCharSequenceExtra(Intent.EXTRA_SUBJECT);
                note.name = (subject != null && subject.length() > 0 ? subject.toString() : "Shared text") + ".txt";
                byte[] bytes = text.toString().getBytes(StandardCharsets.UTF_8);
                note.in = new java.io.ByteArrayInputStream(bytes);
                note.length = bytes.length;
                items.add(note);
            }
        }
        if (items.isEmpty()) {
            finish();
            return;
        }
        // kept open (a small "Saving" box) until all is sent: Android ends a
        // process left with nothing on screen at once, and will not start a
        // service for it from here
        android.widget.TextView label = new android.widget.TextView(this);
        label.setText(items.size() == 1 ? "Saving to ztOS\u2026" : "Saving " + items.size() + " files to ztOS\u2026");
        label.setTextSize(18);
        int pad = (int) (24 * getResources().getDisplayMetrics().density);
        label.setPadding(pad, pad, pad, pad);
        setContentView(label);
        setFinishOnTouchOutside(false);
        final File cache = getCacheDir();
        new Thread(() -> {
            for (Item item : items) send(item, cache);
            runOnUiThread(this::finish);
        }).start();
    }

    @Override public void onBackPressed() { } // (closes when it is done)

    /** The shared file's name and an open stream to it, or null */
    private Item open(Uri uri, String type) {
        ContentResolver resolver = getContentResolver();
        Item item = new Item();
        try {
            if ("file".equals(uri.getScheme())) return null; // (not another app's to give)
            try (Cursor c = resolver.query(uri, new String[] { OpenableColumns.DISPLAY_NAME,
                    OpenableColumns.SIZE }, null, null, null)) {
                if (c != null && c.moveToFirst()) {
                    if (!c.isNull(0)) item.name = c.getString(0);
                    if (!c.isNull(1)) item.length = c.getLong(1);
                }
            } catch (RuntimeException ignored) { }
            if (item.name == null || item.name.isEmpty()) item.name = uri.getLastPathSegment();
            if (item.name == null || item.name.isEmpty()) item.name = "Shared file";
            String own = resolver.getType(uri);
            if (own == null) own = type;
            if (item.name.indexOf('.') < 0 && own != null) {
                String ext = MimeTypeMap.getSingleton().getExtensionFromMimeType(own);
                if (ext != null) item.name += "." + ext;
            }
            AssetFileDescriptor fd = resolver.openAssetFileDescriptor(uri, "r");
            if (fd == null) return null;
            if (fd.getLength() >= 0) item.length = fd.getLength();
            item.in = fd.createInputStream();
            return item;
        } catch (Exception e) {
            return null;
        }
    }

    /** One item to the ztOS side; one whose length is not known is first put in cache */
    private static void send(Item item, File cache) {
        File temp = null;
        HttpURLConnection connection = null;
        InputStream in = item.in;
        try {
            if (item.length < 0) {
                temp = File.createTempFile("share", null, cache);
                long n = 0;
                try (OutputStream out = new FileOutputStream(temp)) {
                    byte[] buf = new byte[65536];
                    for (int r; (r = in.read(buf)) > 0; ) {
                        if ((n += r) > MAX) return;
                        out.write(buf, 0, r);
                    }
                }
                in.close();
                in = new FileInputStream(temp);
                item.length = n;
            }
            if (item.length > MAX) return;
            String endpoint = BuildConfig.ENDPOINT.replaceFirst("/open$", "/save");
            connection = (HttpURLConnection) new URL(endpoint + "?name="
                + URLEncoder.encode(item.name, "UTF-8")).openConnection();
            connection.setConnectTimeout(2500);
            connection.setReadTimeout(30000);
            connection.setInstanceFollowRedirects(false);
            connection.setRequestMethod("POST");
            connection.setDoOutput(true);
            connection.setRequestProperty("Authorization", "Bearer " + BuildConfig.TOKEN);
            connection.setRequestProperty("Content-Type", "application/octet-stream");
            connection.setFixedLengthStreamingMode(item.length);
            try (OutputStream out = connection.getOutputStream()) {
                byte[] buf = new byte[65536];
                long left = item.length;
                for (int r; left > 0 && (r = in.read(buf, 0, (int) Math.min(buf.length, left))) > 0; left -= r)
                    out.write(buf, 0, r);
            }
            connection.getResponseCode();
        } catch (Exception ignored) {
            // the ztOS side says nothing was saved by saying nothing: share again
        } finally {
            try { in.close(); } catch (Exception ignored) { }
            if (connection != null) connection.disconnect();
            if (temp != null) temp.delete();
        }
    }
}
