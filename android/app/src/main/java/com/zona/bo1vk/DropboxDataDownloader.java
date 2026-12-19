package com.zona.bo1vk;

import android.content.res.AssetManager;
import android.util.Base64;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Resumable Dropbox OAuth2 game-data downloader for BO1 Zombies Android.
 * - Uses permanent refresh_token + App Key/Secret to mint fresh 4-hour access_tokens automatically.
 * - Recursively lists /data (with fallback to App Folder root) via files/list_folder + pagination.
 * - Skips files already present with exact size; resumes interrupted .part files via HTTP Range.
 * - Atomically renames .part -> final file only when byte count matches Dropbox metadata.
 */
public final class DropboxDataDownloader {
    private static final String TAG = "BO1-DL";

    // Dev-mode built-in OAuth2 values kept in code; the App Key is never compiled into the APK
    // and is always supplied by the user (or build/dev config) at runtime.

    private static final String TOKEN_URL         = "https://api.dropboxapi.com/oauth2/token";
    private static final String LIST_URL          = "https://api.dropboxapi.com/2/files/list_folder";
    private static final String LIST_CONTINUE_URL = "https://api.dropboxapi.com/2/files/list_folder/continue";
    private static final String DOWNLOAD_URL      = "https://content.dropboxapi.com/2/files/download";

    public interface Listener {
        void onStatus(String message);
        void onProgress(int doneFiles, int totalFiles, long doneBytes, long totalBytes,
                        String currentFile, float speedMBps);
        default void onMediaAssetReady(String relativePath) {}
        default void onWarning(String warning) {}
        void onComplete(int downloadedFiles, int skippedFiles, long totalBytes);
        void onPaused(long doneBytes, long totalBytes);
        void onError(String error);
    }

    public static final class RemoteEntry {
        public final String remotePath;
        public final String relativePath;
        public final long size;

        RemoteEntry(String remotePath, String relativePath, long size) {
            this.remotePath = remotePath;
            this.relativePath = relativePath;
            this.size = size;
        }
    }

    /** Runtime Dropbox OAuth2 credentials supplied by the user or resolved from SharedPreferences. */
    public static final class Credentials {
        public final String appKey;
        public final String appSecret;
        public final String refreshToken;

        public Credentials(String appKey, String appSecret, String refreshToken) {
            this.appKey = appKey != null ? appKey.trim() : "";
            this.appSecret = appSecret != null ? appSecret.trim() : "";
            this.refreshToken = refreshToken != null ? refreshToken.trim() : "";
        }

        public boolean isComplete() {
            return !appKey.isEmpty() && !appSecret.isEmpty() && !refreshToken.isEmpty();
        }
    }

    public static Credentials devCredentials(String appKey) {
        return new Credentials(appKey, DropboxDev.DEV_APP_SECRET, DropboxDev.DEV_REFRESH_TOKEN);
    }

    private final File localDataRoot;
    private final AtomicBoolean cancelled = new AtomicBoolean(false);
    private final AtomicBoolean running   = new AtomicBoolean(false);
    private volatile Credentials credentials;
    private String accessToken = null;
    private long tokenExpiresAtMs = 0L;

    public DropboxDataDownloader(File localDataRoot, Credentials credentials) {
        this.localDataRoot = localDataRoot;
        this.credentials = credentials;
    }

    public void setCredentials(Credentials credentials) {
        this.credentials = credentials;
        this.accessToken = null;
        this.tokenExpiresAtMs = 0L;
    }

    /**
     * Local-only manifest check: true when every file required for the zone already exists
     * under BO1/data with the exact manifest size. Makes zero network calls.
     */
    public static boolean hasAllLocalManifestFiles(AssetManager assets, File localDataRoot, String zone) {
        if (assets == null || localDataRoot == null || zone == null || zone.isEmpty()) return false;
        List<RemoteEntry> required = loadManifestForMap(assets, zone);
        if (required.isEmpty()) return false;
        for (RemoteEntry req : required) {
            File dst = new File(localDataRoot, req.relativePath);
            if (!dst.exists() || !dst.isFile() || dst.length() != req.size) {
                return false;
            }
        }
        return true;
    }

    /** True for Dropbox token/API rejections caused by wrong or expired user credentials. */
    public static boolean isAuthError(Throwable t) {
        String m = t != null ? t.getMessage() : null;
        if (m == null) return false;
        return m.contains("OAuth2 refresh HTTP 400")
                || m.contains("OAuth2 refresh HTTP 401")
                || m.contains("Dropbox API HTTP 401")
                || m.contains("Dropbox API HTTP 403")
                || m.contains("Dropbox API unauthorized");
    }

    public boolean isRunning() {
        return running.get();
    }

    public void cancel() {
        cancelled.set(true);
    }

    public void startAsync(final Listener listener) {
        startAsyncForMap(null, null, listener);
    }

    public void startAsyncForMap(final String zone, final String slug, final Listener listener) {
        if (!running.compareAndSet(false, true)) return;
        cancelled.set(false);
        Thread t = new Thread(() -> {
            try {
                runSync(zone, slug, listener);
            } catch (Throwable ex) {
                Log.e(TAG, "Download failed", ex);
                if (listener != null) {
                    listener.onError(ex.getMessage() != null ? ex.getMessage() : ex.getClass().getSimpleName());
                }
            } finally {
                running.set(false);
            }
        }, "BO1-DropboxSync");
        t.start();
    }

    /**
     * Local-first per-map verification using bundled assets/manifests/map_files.json:
     * 1. Checks every required file locally (0 network calls, NO Dropbox token minted).
     * 2. Only if at least one file is missing or its size changed (e.g. manifest update),
     *    generates a fresh Dropbox access_token and downloads/resumes ONLY the missing files.
     */
    public boolean verifyAndSyncFromManifestBlocking(AssetManager assets, String zone, String slug,
                                                     Listener listener) throws Exception {
        if (!running.compareAndSet(false, true)) return false;
        cancelled.set(false);
        try {
            return runLocalFirstManifestSync(assets, zone, slug, listener);
        } finally {
            running.set(false);
        }
    }

    private boolean runLocalFirstManifestSync(AssetManager assets, String zone, String slug,
                                              Listener listener) throws Exception {
        if (listener != null) listener.onStatus("Verificando archivos locales...");
        List<RemoteEntry> required = loadManifestForMap(assets, zone);
        if (required.isEmpty()) {
            // Fallback to full Dropbox listing if manifest not found
            return runSync(zone, slug, listener);
        }

        // Step 1: Pure local verification (ZERO network, ZERO Dropbox token!)
        List<RemoteEntry> missingLocal = new ArrayList<>();
        long totalManifestBytes = 0L;
        long verifiedBytes = 0L;
        int verifiedCount = 0;
        for (int i = 0; i < required.size(); i++) {
            RemoteEntry req = required.get(i);
            totalManifestBytes += req.size;
            File dst = new File(localDataRoot, req.relativePath);
            if (dst.exists() && dst.isFile() && dst.length() == req.size) {
                verifiedBytes += req.size;
                verifiedCount++;
            } else {
                missingLocal.add(req);
            }
        }

        Log.i(TAG, String.format(Locale.US,
                "Local manifest check [%s]: ok=%d/%d, missing=%d",
                zone, verifiedCount, required.size(), missingLocal.size()));

        if (missingLocal.isEmpty()) {
            if (listener != null) {
                listener.onComplete(0, verifiedCount, totalManifestBytes);
            }
            return true;
        }

        // Step 2: At least one file is missing/outdated -> NOW mint a fresh Dropbox token and sync!
        if (!localDataRoot.exists() && !localDataRoot.mkdirs()) {
            throw new IOException("No se pudo crear " + localDataRoot.getAbsolutePath());
        }
        if (listener != null) listener.onStatus("Conectando con Dropbox...");
        ensureAccessToken(false);

        if (listener != null) listener.onStatus("Consultando archivos faltantes...");
        List<RemoteEntry> allRemote = listAllRemoteFiles();
        if (allRemote.isEmpty()) {
            throw new IOException("La carpeta de Dropbox esta vacia.");
        }

        // Index remote files by lowercase relative path for exact case + size matching
        Map<String, RemoteEntry> remoteByLower = new HashMap<>(allRemote.size() * 2);
        for (RemoteEntry r : allRemote) {
            remoteByLower.put(r.relativePath.toLowerCase(Locale.US), r);
        }

        List<RemoteEntry> pending = new ArrayList<>();
        long totalDownloadBytes = 0L;
        long alreadyPartBytes = 0L;
        int missingRemoteCount = 0;
        String firstMissingRemote = null;
        for (RemoteEntry m : missingLocal) {
            RemoteEntry remote = remoteByLower.get(m.relativePath.toLowerCase(Locale.US));
            if (remote == null) {
                missingRemoteCount++;
                if (firstMissingRemote == null) firstMissingRemote = m.relativePath;
                Log.w(TAG, "Manifest file not found in Dropbox: " + m.relativePath);
                continue;
            }
            File dst = new File(localDataRoot, remote.relativePath);
            if (dst.exists() && dst.isFile() && dst.length() == remote.size) continue;
            totalDownloadBytes += remote.size;
            File part = new File(dst.getPath() + ".part");
            if (part.exists() && part.isFile() && part.length() > 0 && part.length() < remote.size) {
                alreadyPartBytes += part.length();
            }
            pending.add(remote);
        }

        if (missingRemoteCount > 0 && listener != null) {
            listener.onWarning("No encontrado en Dropbox (" + missingRemoteCount + "): " + firstMissingRemote);
        }

        if (pending.isEmpty()) {
            // All files that exist on Dropbox are already present locally!
            if (listener != null) {
                listener.onComplete(0, verifiedCount, totalManifestBytes);
            }
            return true;
        }

        // Priority order: loading art .webp and video .webm FIRST!
        Collections.sort(pending, (a, b) -> Integer.compare(downloadPriority(a.relativePath), downloadPriority(b.relativePath)));

        Log.i(TAG, String.format(Locale.US,
                "Downloading missing [%s]: %d files (%.1f MB, resumed=%.1f MB)",
                zone, pending.size(), totalDownloadBytes / (1024.0 * 1024.0),
                alreadyPartBytes / (1024.0 * 1024.0)));

        final long[] sharedDoneBytes = { alreadyPartBytes };
        final int totalToDownload = pending.size();
        int doneFiles = 0;

        if (listener != null) {
            listener.onProgress(0, totalToDownload, sharedDoneBytes[0], totalDownloadBytes,
                    pending.get(0).relativePath, 0f);
        }

        for (RemoteEntry entry : pending) {
            if (cancelled.get()) {
                if (listener != null) listener.onPaused(sharedDoneBytes[0], totalDownloadBytes);
                return false;
            }
            boolean ok = downloadFileWithRetry(entry, doneFiles, totalToDownload,
                    sharedDoneBytes, totalDownloadBytes, listener);
            if (!ok) {
                if (cancelled.get()) {
                    if (listener != null) listener.onPaused(sharedDoneBytes[0], totalDownloadBytes);
                    return false;
                }
                throw new IOException("Fallo descargando " + entry.relativePath);
            }
            doneFiles++;
            if (listener != null) {
                if (downloadPriority(entry.relativePath) <= 1) {
                    listener.onMediaAssetReady(entry.relativePath);
                }
                listener.onProgress(doneFiles, totalToDownload, sharedDoneBytes[0], totalDownloadBytes,
                        entry.relativePath, 0f);
            }
        }

        if (listener != null) {
            listener.onComplete(doneFiles, verifiedCount, totalDownloadBytes);
        }
        return true;
    }

    private static List<RemoteEntry> loadManifestForMap(AssetManager assets, String zone) {
        List<RemoteEntry> out = new ArrayList<>();
        if (assets == null || zone == null || zone.isEmpty()) return out;
        try (InputStream is = assets.open("manifests/map_files.json")) {
            String raw = readStreamToString(is);
            JSONObject root = new JSONObject(raw);
            appendManifestArray(root.optJSONArray("common"), out);
            JSONObject mapsObj = root.optJSONObject("maps");
            if (mapsObj != null) {
                appendManifestArray(mapsObj.optJSONArray(zone), out);
            }
        } catch (Exception e) {
            Log.w(TAG, "Could not read assets/manifests/map_files.json: " + e.getMessage());
        }
        return out;
    }

    private static void appendManifestArray(JSONArray arr, List<RemoteEntry> out) {
        if (arr == null) return;
        for (int i = 0; i < arr.length(); i++) {
            JSONObject o = arr.optJSONObject(i);
            if (o == null) continue;
            String rel = o.optString("path", "");
            long sz = o.optLong("size", 0L);
            if (!rel.isEmpty()) {
                out.add(new RemoteEntry("/data/" + rel, rel, sz));
            }
        }
    }

    /**
     * Blocking per-map sync called directly inside the map loading screen thread.
     * Returns true if sync completed (all required files present), false if cancelled.
     * Throws IOException on network/Dropbox errors so the caller can decide offline fallback vs retry.
     */
    public boolean syncForMapBlocking(String zone, String slug, Listener listener) throws Exception {
        if (!running.compareAndSet(false, true)) return false;
        cancelled.set(false);
        try {
            return runSync(zone, slug, listener);
        } finally {
            running.set(false);
        }
    }

    private boolean runSync(String filterZone, String filterSlug, Listener listener) throws Exception {
        if (!localDataRoot.exists() && !localDataRoot.mkdirs()) {
            throw new IOException("No se pudo crear " + localDataRoot.getAbsolutePath());
        }

        if (listener != null) listener.onStatus("Conectando con Dropbox...");
        ensureAccessToken(false);

        if (listener != null) listener.onStatus("Verificando archivos requeridos...");
        List<RemoteEntry> allEntries = listAllRemoteFiles();
        if (allEntries.isEmpty()) {
            throw new IOException("La carpeta de Dropbox esta vacia (sube 'data' a Apps/<tu-app>/data).");
        }

        List<RemoteEntry> entries = new ArrayList<>();
        for (RemoteEntry e : allEntries) {
            if (filterZone == null || filterZone.isEmpty()
                    || isRequiredForMap(e.relativePath, filterZone, filterSlug)) {
                entries.add(e);
            }
        }
        if (entries.isEmpty()) {
            throw new IOException("No se encontraron archivos para " + filterZone + " en Dropbox.");
        }

        // Priority order: loading screen artwork & video FIRST so they play while .ff/.iwd download!
        Collections.sort(entries, (a, b) -> Integer.compare(downloadPriority(a.relativePath), downloadPriority(b.relativePath)));

        long totalBytes = 0L;
        long doneBytes = 0L;
        int doneFiles = 0;
        int skippedFiles = 0;
        int downloadedFiles = 0;
        List<RemoteEntry> pending = new ArrayList<>();

        for (RemoteEntry e : entries) {
            totalBytes += e.size;
            File dst = new File(localDataRoot, e.relativePath);
            if (dst.exists() && dst.isFile() && dst.length() == e.size) {
                doneBytes += e.size;
                doneFiles++;
                skippedFiles++;
            } else {
                File part = new File(dst.getPath() + ".part");
                if (part.exists() && part.isFile() && part.length() > 0 && part.length() < e.size) {
                    doneBytes += part.length();
                }
                pending.add(e);
            }
        }

        Log.i(TAG, String.format(Locale.US,
                "Sync plan [%s/%s]: required=%d files (%.1f MB), skipped=%d, pending=%d",
                filterZone != null ? filterZone : "ALL",
                filterSlug != null ? filterSlug : "*",
                entries.size(), totalBytes / (1024.0 * 1024.0), skippedFiles, pending.size()));

        if (pending.isEmpty()) {
            if (listener != null) {
                listener.onComplete(0, skippedFiles, totalBytes);
            }
            return true;
        }

        if (listener != null) {
            listener.onProgress(doneFiles, entries.size(), doneBytes, totalBytes,
                    pending.get(0).relativePath, 0f);
        }

        final long[] sharedDoneBytes = { doneBytes };
        final int totalFiles = entries.size();

        for (RemoteEntry entry : pending) {
            if (cancelled.get()) {
                if (listener != null) listener.onPaused(sharedDoneBytes[0], totalBytes);
                return false;
            }
            boolean ok = downloadFileWithRetry(entry, doneFiles, totalFiles, sharedDoneBytes, totalBytes, listener);
            if (!ok) {
                if (cancelled.get()) {
                    if (listener != null) listener.onPaused(sharedDoneBytes[0], totalBytes);
                    return false;
                }
                throw new IOException("Fallo descargando " + entry.relativePath);
            }
            doneFiles++;
            downloadedFiles++;
            if (listener != null) {
                if (downloadPriority(entry.relativePath) <= 1) {
                    listener.onMediaAssetReady(entry.relativePath);
                }
                listener.onProgress(doneFiles, totalFiles, sharedDoneBytes[0], totalBytes, entry.relativePath, 0f);
            }
        }

        if (listener != null) {
            listener.onComplete(downloadedFiles, skippedFiles, totalBytes);
        }
        return true;
    }

    private static int downloadPriority(String relPath) {
        String p = relPath.toLowerCase(Locale.US);
        if (p.endsWith(".webp") || p.endsWith(".png")) return 0; // Backdrop art first
        if (p.endsWith(".webm")) return 1;                        // Loading story video/audio second
        if (p.endsWith(".txt") || p.endsWith(".info")) return 2;
        return 3;                                                 // .ff and .iwd assets
    }

    /**
     * Determines whether a file under /data is required for the given Zombies map (zone, slug).
     * Automatically includes ALL shared base files and ALL map-specific files (future-proof for updates!).
     */
    public static boolean isRequiredForMap(String relPath, String zone, String slug) {
        if (relPath == null || relPath.isEmpty()) return false;
        String p = relPath.replace('\\', '/').toLowerCase(Locale.US);
        String z = zone != null ? zone.toLowerCase(Locale.US) : "";
        String s = slug != null ? slug.toLowerCase(Locale.US) : "";

        // Exclude PC-only Chromium profile and unused mods
        if (p.startsWith("webview_profile/") || p.startsWith("game/mods/")) return false;
        if (p.equals("manifest_report.json")) return false;

        // 1. Per-map IWD/assets under maps/<slug>/
        if (p.startsWith("maps/")) {
            return !s.isEmpty() && p.startsWith("maps/" + s + "/");
        }

        // 2. Loading screen videos under game/web/video/ (only this map's VP9 .webm; skip .av1.webm duplicate)
        if (p.startsWith("game/web/video/")) {
            if (p.endsWith(".av1.webm")) return false;
            return !z.isEmpty() && p.equals("game/web/video/" + z + "_load.webm");
        }

        // 3. Loading screen artwork under vel.gg/
        if (p.startsWith("vel.gg/")) {
            String fname = p.substring(p.lastIndexOf('/') + 1);
            if (fname.startsWith("loadscreen_zombie_")) {
                return !z.isEmpty() && fname.startsWith("loadscreen_" + z + ".");
            }
            return true; // Any shared UI/art asset
        }

        // 4. FastFiles under game/zone/Common/
        if (p.startsWith("game/zone/common/")) {
            String fname = p.substring("game/zone/common/".length());
            if (fname.startsWith("zombie_")) {
                return !z.isEmpty() && (fname.equals(z + ".ff") || fname.startsWith(z + "_"));
            }
            return true; // common_zombie.ff, code_post_gfx_mp.ff, patch_mp.ff, and any future base .ff
        }

        // 5. Localized FastFiles under game/zone/english/
        if (p.startsWith("game/zone/english/")) {
            String fname = p.substring("game/zone/english/".length());
            if (fname.startsWith("en_zombie_")) {
                return !z.isEmpty() && (fname.equals("en_" + z + ".ff") || fname.startsWith("en_" + z + "_"));
            }
            return true; // en_common_zombie.ff, en_code_post_gfx*, en_patch*, and any future localized base .ff
        }

        // 6. All shared files under game/main/ and game/ root (iw_*.iwd, localized_English_*.iwd, localization.txt, etc.)
        if (p.startsWith("game/main/") || p.startsWith("game/")) {
            return true;
        }

        return false;
    }

    public Credentials authenticate(boolean allowCode) throws Exception {
        try {
            ensureAccessToken(false);
        } catch (IOException ex) {
            if (!allowCode || !isAuthError(ex)) throw ex;
            requestToken(credentials, true);
        }
        return credentials;
    }

    private synchronized void ensureAccessToken(boolean forceRefresh) throws Exception {
        Credentials creds = this.credentials;
        if (creds == null || !creds.isComplete()) {
            throw new IOException("Faltan credenciales de Dropbox (App Key, Secret y Code).");
        }
        long now = System.currentTimeMillis();
        if (!forceRefresh && accessToken != null && now < tokenExpiresAtMs - 60_000L) {
            return;
        }
        requestToken(creds, false);
    }

    private void requestToken(Credentials creds, boolean exchangeCode) throws Exception {
        String basic = Base64.encodeToString(
                (creds.appKey + ":" + creds.appSecret).getBytes(StandardCharsets.UTF_8),
                Base64.NO_WRAP);
        String form = (exchangeCode ? "grant_type=authorization_code&code=" : "grant_type=refresh_token&refresh_token=")
                + URLEncoder.encode(creds.refreshToken, "UTF-8");

        HttpURLConnection conn = (HttpURLConnection) new URL(TOKEN_URL).openConnection();
        conn.setRequestMethod("POST");
        conn.setConnectTimeout(15_000);
        conn.setReadTimeout(20_000);
        conn.setDoOutput(true);
        conn.setRequestProperty("Authorization", "Basic " + basic);
        conn.setRequestProperty("Content-Type", "application/x-www-form-urlencoded");
        try (OutputStream os = conn.getOutputStream()) {
            os.write(form.getBytes(StandardCharsets.UTF_8));
        }

        int code = conn.getResponseCode();
        String resp = readStreamToString(code >= 200 && code < 300 ? conn.getInputStream() : conn.getErrorStream());
        conn.disconnect();
        if (code < 200 || code >= 300) {
            throw new IOException("OAuth2 refresh HTTP " + code);
        }
        JSONObject obj = new JSONObject(resp);
        if (exchangeCode) {
            String refresh = obj.optString("refresh_token", "");
            if (refresh.isEmpty()) throw new IOException("OAuth2 refresh HTTP 400: offline access required");
            credentials = new Credentials(creds.appKey, creds.appSecret, refresh);
        }
        accessToken = obj.getString("access_token");
        long expiresInSec = obj.optLong("expires_in", 14400L);
        tokenExpiresAtMs = System.currentTimeMillis() + expiresInSec * 1000L;
        Log.i(TAG, "Dropbox access_token refreshed (expires in " + expiresInSec + "s)");
    }

    private List<RemoteEntry> listAllRemoteFiles() throws Exception {
        // Try "/data" first; if path/not_found, fall back to App Folder root ""
        List<RemoteEntry> out = new ArrayList<>();
        String basePath = "/data";
        JSONObject first;
        try {
            first = postJson(LIST_URL, "{\"path\":\"/data\",\"recursive\":true,\"include_mounted_folders\":true}");
        } catch (IOException e) {
            if (e.getMessage() != null && e.getMessage().contains("not_found")) {
                basePath = "";
                first = postJson(LIST_URL, "{\"path\":\"\",\"recursive\":true,\"include_mounted_folders\":true}");
            } else {
                throw e;
            }
        }
        collectEntries(first, basePath, out);
        boolean hasMore = first.optBoolean("has_more", false);
        String cursor = first.optString("cursor", "");
        while (hasMore && !cancelled.get()) {
            JSONObject req = new JSONObject();
            req.put("cursor", cursor);
            JSONObject page = postJson(LIST_CONTINUE_URL, req.toString());
            collectEntries(page, basePath, out);
            hasMore = page.optBoolean("has_more", false);
            cursor = page.optString("cursor", "");
        }
        return out;
    }

    private static void collectEntries(JSONObject page, String basePath, List<RemoteEntry> out) {
        JSONArray arr = page.optJSONArray("entries");
        if (arr == null) return;
        String prefixLower = basePath.isEmpty() ? "/" : (basePath.toLowerCase(Locale.US) + "/");
        for (int i = 0; i < arr.length(); i++) {
            JSONObject it = arr.optJSONObject(i);
            if (it == null) continue;
            if (!"file".equals(it.optString(".tag"))) continue;
            String display = it.optString("path_display", "");
            String lower   = it.optString("path_lower", display.toLowerCase(Locale.US));
            long size      = it.optLong("size", 0L);
            if (display.isEmpty()) continue;

            String rel;
            if (lower.startsWith(prefixLower)) {
                rel = display.substring(prefixLower.length());
            } else if (display.startsWith("/")) {
                rel = display.substring(1);
            } else {
                rel = display;
            }
            if (rel.isEmpty() || rel.contains("..")) continue;
            out.add(new RemoteEntry(display, rel, size));
        }
    }

    private JSONObject postJson(String urlStr, String body) throws Exception {
        for (int attempt = 0; attempt < 2; attempt++) {
            ensureAccessToken(attempt > 0);
            HttpURLConnection conn = (HttpURLConnection) new URL(urlStr).openConnection();
            conn.setRequestMethod("POST");
            conn.setConnectTimeout(15_000);
            conn.setReadTimeout(30_000);
            conn.setDoOutput(true);
            conn.setRequestProperty("Authorization", "Bearer " + accessToken);
            conn.setRequestProperty("Content-Type", "application/json");
            try (OutputStream os = conn.getOutputStream()) {
                os.write(body.getBytes(StandardCharsets.UTF_8));
            }
            int code = conn.getResponseCode();
            String resp = readStreamToString(code >= 200 && code < 300 ? conn.getInputStream() : conn.getErrorStream());
            conn.disconnect();
            if (code == 401 && attempt == 0) continue;
            if (code < 200 || code >= 300) {
                throw new IOException("Dropbox API HTTP " + code + ": " + resp);
            }
            return new JSONObject(resp);
        }
        throw new IOException("Dropbox API unauthorized");
    }

    private boolean downloadFileWithRetry(RemoteEntry entry, int doneFiles, int totalFiles,
                                          long[] sharedDoneBytes, long totalBytes,
                                          Listener listener) throws Exception {
        File finalFile = new File(localDataRoot, entry.relativePath);
        File parent = finalFile.getParentFile();
        if (parent != null && !parent.exists() && !parent.mkdirs()) {
            throw new IOException("No se pudo crear directorio " + parent.getAbsolutePath());
        }
        File partFile = new File(finalFile.getPath() + ".part");

        // Handle 0-byte files cleanly
        if (entry.size == 0L) {
            if (!finalFile.exists()) finalFile.createNewFile();
            return true;
        }

        // If .part was already completely written before an abrupt kill, just finalize it
        if (partFile.exists() && partFile.length() == entry.size) {
            if (finalFile.exists()) finalFile.delete();
            if (partFile.renameTo(finalFile)) return true;
        } else if (partFile.exists() && partFile.length() > entry.size) {
            partFile.delete();
        }

        IOException lastErr = null;
        for (int attempt = 0; attempt < 4; attempt++) {
            if (cancelled.get()) return false;
            try {
                ensureAccessToken(false);
                long existingPart = (partFile.exists() && partFile.isFile()) ? partFile.length() : 0L;
                if (existingPart >= entry.size) existingPart = 0L;

                HttpURLConnection conn = (HttpURLConnection) new URL(DOWNLOAD_URL).openConnection();
                conn.setRequestMethod("POST");
                conn.setConnectTimeout(20_000);
                conn.setReadTimeout(30_000);
                conn.setRequestProperty("Authorization", "Bearer " + accessToken);
                JSONObject arg = new JSONObject();
                arg.put("path", entry.remotePath);
                conn.setRequestProperty("Dropbox-API-Arg", toAsciiJson(arg.toString()));
                if (existingPart > 0L) {
                    conn.setRequestProperty("Range", "bytes=" + existingPart + "-");
                }

                int code = conn.getResponseCode();
                if (code == 401) {
                    conn.disconnect();
                    ensureAccessToken(true);
                    continue;
                }
                if (code == 429 || (code >= 500 && code < 600)) {
                    conn.disconnect();
                    Thread.sleep(1500L * (attempt + 1));
                    continue;
                }
                if (code != 200 && code != 206) {
                    String err = readStreamToString(conn.getErrorStream());
                    conn.disconnect();
                    throw new IOException("HTTP " + code + " en " + entry.relativePath + ": " + err);
                }

                boolean append = (code == 206 && existingPart > 0L);
                if (!append && existingPart > 0L) {
                    // Server sent full file (200) instead of 206; adjust progress counter
                    sharedDoneBytes[0] = Math.max(0L, sharedDoneBytes[0] - existingPart);
                }

                byte[] buf = new byte[65536];
                long lastUiMs = System.currentTimeMillis();
                long windowBytes = 0L;
                try (InputStream is = new BufferedInputStream(conn.getInputStream(), 65536);
                     OutputStream os = new BufferedOutputStream(new FileOutputStream(partFile, append), 65536)) {
                    int n;
                    while ((n = is.read(buf)) != -1) {
                        os.write(buf, 0, n);
                        sharedDoneBytes[0] += n;
                        windowBytes += n;
                        long now = System.currentTimeMillis();
                        if (now - lastUiMs >= 250L) {
                            float dtSec = (now - lastUiMs) / 1000.0f;
                            float mbps = (dtSec > 0.01f) ? (windowBytes / (1024f * 1024f)) / dtSec : 0f;
                            if (listener != null) {
                                listener.onProgress(doneFiles, totalFiles, sharedDoneBytes[0], totalBytes,
                                        entry.relativePath, mbps);
                            }
                            lastUiMs = now;
                            windowBytes = 0L;
                        }
                        if (cancelled.get()) {
                            os.flush();
                            conn.disconnect();
                            return false;
                        }
                    }
                    os.flush();
                } finally {
                    conn.disconnect();
                }

                if (partFile.length() == entry.size) {
                    if (finalFile.exists()) finalFile.delete();
                    if (!partFile.renameTo(finalFile)) {
                        throw new IOException("No se pudo renombrar " + partFile.getName());
                    }
                    return true;
                }
                // Partial read ended early (dropped connection) -> loop will resume via Range!
                lastErr = new IOException("Descarga incompleta (" + partFile.length() + "/" + entry.size + ")");
            } catch (IOException ex) {
                lastErr = ex;
                Log.w(TAG, "Retry " + (attempt + 1) + " for " + entry.relativePath + ": " + ex.getMessage());
                if (!cancelled.get()) {
                    try { Thread.sleep(1000L * (attempt + 1)); } catch (InterruptedException ignored) {}
                }
            }
        }
        if (lastErr != null) throw lastErr;
        return false;
    }

    // Dropbox-API-Arg header requires ASCII-safe JSON (escaped unicode for non-ASCII chars)
    private static String toAsciiJson(String s) {
        StringBuilder sb = new StringBuilder(s.length());
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c < 0x80) sb.append(c);
            else sb.append(String.format(Locale.US, "\\u%04x", (int) c));
        }
        return sb.toString();
    }

    private static String readStreamToString(InputStream is) throws IOException {
        if (is == null) return "";
        try (InputStream in = is; ByteArrayOutputStream bos = new ByteArrayOutputStream()) {
            byte[] b = new byte[4096];
            int n;
            while ((n = in.read(b)) != -1) bos.write(b, 0, n);
            return bos.toString("UTF-8");
        }
    }
}
