# Open in ztOS

Android in Waydroid has no web browser of its own. This app is one to Android:
a web link an Android app opens goes to the ztOS browser (Superscan, through
`xdg-open`). A link an Android app claims by its site (YouTube: NewPipe,
YouTube) goes to that app, with Android's chooser when there are several.

It also hands files from ztOS's Files app to Android apps ("open with Android
app"): `ztos-waydroid-recover view` copies the file into this app's own
`files/view` folder and starts `View` with the file's name, type and the token;
`View` opens it in the app for its type, which gets read and write access to
that one file through the app's provider (`Files`, not exported). No app needs
Android's storage permission, and edits stay in the copy.

And it is "Save to ztOS" in Android's share sheet (`Share`): what an app shares
is POSTed to `/save?name=NAME` with the same token, and the receiver keeps it
in Downloads under a name not yet taken ("photo (2).jpg"), with a notice that
opens Files. A web link shared as text opens in the browser; other text is
saved as a .txt file. Files up to 1 GB, never filling the disk past 256 MB
free. A small "Saving to ztOS…" box stays up until all is sent: Android ends
the process of an activity with nothing on screen at once, and refuses it a
background service.

Files' "share with Android app" goes the same way as "open with Android app"
(`ztos-waydroid-recover view FILE TYPE share`): `View` with `action=send` gives
the copy, read only, to Android's share sheet, without "Save to ztOS" in it.
The share sheet's window is "android"; when one app alone takes the type,
Android opens it without asking, and that app's window is the one brought up.

The app POSTs the link to `receiver.py` on the host side of waydroid0
(192.168.240.1:17893), with a token baked into the app at build time. Only
http and https links with a host are opened; nothing else is accepted.

Build (Android SDK: platforms;android-30 and build-tools; keep the work folder,
which holds the token and the signing key, out of the repository):

    PATH=$ANDROID_SDK/build-tools/34.0.0:$PATH ./build.py --work ~/ztos-build/links

Install on the phone:

    install -Dm600 WORK/link-bridge.token ~/.config/ztos/link-bridge.token
    sudo install -m755 receiver.py /usr/local/libexec/ztos-waydroid-links
    install -Dm644 ztos-waydroid-links.service ~/.config/systemd/user/
    systemctl --user daemon-reload
    systemctl --user enable --now ztos-waydroid-links.service
    waydroid app install WORK/ztos-links.apk
    # inside Android, as root:
    cmd role add-role-holder android.app.role.BROWSER org.ztos.links 0
