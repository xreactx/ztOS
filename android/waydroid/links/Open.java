package org.ztos.links;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.net.Uri;
import android.os.Bundle;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import org.json.JSONObject;

/**
 * Android's web browser in ztOS: hands an http(s) link to the ztOS side, which
 * opens it in its browser. A link some other Android app claims by its site
 * (a YouTube link: NewPipe, YouTube) goes to that app instead, as it would on
 * a phone where the browser is not the only choice.
 */
public final class Open extends Activity {
    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        Intent in = getIntent();
        Uri uri = in == null ? null : in.getData();
        String scheme = uri == null ? null : uri.getScheme();
        if (uri != null && ("http".equalsIgnoreCase(scheme) || "https".equalsIgnoreCase(scheme))
                && !toSiteApp(uri))
            send(uri.toString());
        finish(); // Theme.NoDisplay: finish before onResume
    }

    /** true when an app that names this link's site took it */
    private boolean toSiteApp(Uri uri) {
        Intent view = new Intent(Intent.ACTION_VIEW, uri);
        view.addCategory(Intent.CATEGORY_BROWSABLE);
        List<ResolveInfo> all = getPackageManager().queryIntentActivities(view,
            PackageManager.MATCH_ALL | PackageManager.GET_RESOLVED_FILTER);
        List<ComponentName> site = new ArrayList<>();
        List<ComponentName> others = new ArrayList<>();
        for (ResolveInfo r : all) {
            ComponentName c = new ComponentName(r.activityInfo.packageName, r.activityInfo.name);
            if (r.activityInfo.packageName.equals(getPackageName())) continue;
            if (r.filter != null && r.filter.countDataAuthorities() > 0) site.add(c);
            else others.add(c);
        }
        if (site.isEmpty()) return false;
        view.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        try {
            if (site.size() == 1) {
                view.setComponent(site.get(0));
                startActivity(view);
            } else {
                // Android's own chooser, without this app (or other plain browsers) in it
                List<ComponentName> leave = new ArrayList<>(others);
                leave.add(new ComponentName(this, Open.class));
                Intent pick = Intent.createChooser(view, null);
                pick.putExtra(Intent.EXTRA_EXCLUDE_COMPONENTS, leave.toArray(new ComponentName[0]));
                pick.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                startActivity(pick);
            }
            return true;
        } catch (RuntimeException e) {
            return false;
        }
    }

    private static void send(final String url) {
        if (url.length() > 4096) return;
        new Thread(() -> {
            HttpURLConnection connection = null;
            try {
                JSONObject payload = new JSONObject();
                payload.put("url", url);
                byte[] bytes = payload.toString().getBytes(StandardCharsets.UTF_8);
                connection = (HttpURLConnection) new URL(BuildConfig.ENDPOINT).openConnection();
                connection.setConnectTimeout(2500); connection.setReadTimeout(2500);
                connection.setInstanceFollowRedirects(false);
                connection.setRequestMethod("POST"); connection.setDoOutput(true);
                connection.setRequestProperty("Authorization", "Bearer " + BuildConfig.TOKEN);
                connection.setRequestProperty("Content-Type", "application/json");
                connection.setFixedLengthStreamingMode(bytes.length);
                try (java.io.OutputStream output = connection.getOutputStream()) { output.write(bytes); }
                connection.getResponseCode();
            } catch (Exception ignored) {
                // nothing to retry: the person taps the link again
            } finally {
                if (connection != null) connection.disconnect();
            }
        }).start();
    }
}
