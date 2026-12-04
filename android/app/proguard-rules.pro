# Keep SDL JNI entry points.
-keep class org.libsdl.app.** { *; }

# Keep MainActivity methods called by name from native JNI helpers.
-keepclassmembers class dev.pp_browser.app.MainActivity {
    public void setAppAppearance(java.lang.String);
    public void showLocalNotification(java.lang.String, java.lang.String, java.lang.String, int);
    public void setUnreadBadgeCount(int);
    public void clearLocalNotification(java.lang.String);
    public java.lang.String getStableDeviceId();
    public java.lang.String getPreferredLanguageTags();
    public boolean isActiveNetworkWifi();
    public void startNetworkMonitor();
    public void stopNetworkMonitor();
    public static void startCameraCapture(int, int, long);
    public static java.lang.String captureScratchDir();
    public static java.lang.String secureBlobWrite(byte[], byte[], boolean);
    public static byte[] secureBlobLookup(byte[]);
    public static java.lang.String secureBlobDelete(byte[]);
    public static boolean isDeviceLocked();
    public static int bootCount();
    public static boolean isAppShown();
    public boolean isSoftKeyboardShowing();
    private static native void nativeOnUserPresent();
}

# Native CameraCapture_Android.cpp delivers the camera result through this JNI entry point.
-keepclassmembers class dev.pp_browser.app.PpCameraCapture {
    public static native void nativeCameraCaptureResult(int, java.lang.String);
}

# Native NetworkMonitor calls back through this JNI entry point.
-keepclassmembers class dev.pp_browser.app.PpNetworkMonitor {
    static native void nativeOnNetworkState(boolean, int, boolean, java.lang.String);
}
