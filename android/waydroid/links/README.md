# Open in ztOS

Android in Waydroid has no web browser of its own. This app is one to Android:
a web link an Android app opens goes to the ztOS browser (Superscan, through
`xdg-open`). A link an Android app claims by its site (YouTube: NewPipe,
YouTube) goes to that app, with Android's chooser when there are several.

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
