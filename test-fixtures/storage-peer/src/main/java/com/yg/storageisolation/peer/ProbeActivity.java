package com.yg.storageisolation.peer;

import android.app.Activity;
import android.app.DownloadManager;
import android.content.ContentValues;
import android.net.Uri;
import android.os.Bundle;
import android.provider.MediaStore;
import android.util.Log;
import java.io.File;
import java.io.FileOutputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/** Test fixture with fixed paths; never included in the manager APK. */
public final class ProbeActivity extends Activity {
    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        try {
            if ("provider_delete".equals(getIntent().getStringExtra("provider_test"))) {
                Uri uri = Uri.parse(getIntent().getStringExtra("uri"));
                int count = getContentResolver().delete(uri, null, null);
                Log.i("YGProviderProbe", "PROVIDER_DELETE_COUNT=" + count + " uri=" + uri);
                return;
            }
            String providerTest = getIntent().getStringExtra("provider_test");
            if ("multiuser_io".equals(providerTest)) {
                String token = getIntent().getStringExtra("probe_token");
                if (token == null || !token.matches("[0-9a-f]{12}")) throw new IllegalArgumentException("invalid probe token");
                File root = android.os.Environment.getExternalStorageDirectory();
                Log.i("YGSharedProbe", "MULTIUSER_ROOT uid=" + android.os.Process.myUid() + " path=" + root);
                if (new File(root, "YGUserPublic-" + token + ".txt").exists()) {
                    throw new IllegalStateException("public marker visible inside isolation");
                }
                String content = "user-probe:" + android.os.Process.myUid();
                Files.write(new File(root, "YGUserPrivate-" + token + ".txt").toPath(),
                        content.getBytes(StandardCharsets.UTF_8), java.nio.file.StandardOpenOption.CREATE_NEW);
                Log.i("YGSharedProbe", "MULTIUSER_IO_PASS uid=" + android.os.Process.myUid());
                finish();
                return;
            }
            if ("document_tree".equals(providerTest)) {
                android.content.Intent picker = new android.content.Intent(android.content.Intent.ACTION_OPEN_DOCUMENT_TREE);
                picker.putExtra(android.provider.DocumentsContract.EXTRA_INITIAL_URI,
                        Uri.parse(getIntent().getStringExtra("initial_uri")));
                startActivityForResult(picker, 71);
                return;
            }
            if ("mapping_io".equals(providerTest)) {
                File directory = new File("/storage/emulated/0/Download/YGMappingApp/Nested");
                String seed = new String(Files.readAllBytes(new File(directory, "seed.txt").toPath()), StandardCharsets.UTF_8);
                if (!"mapping-seed".equals(seed)) throw new IllegalStateException("mapping seed mismatch");
                try (FileOutputStream out = new FileOutputStream(new File(directory, "written.txt"))) {
                    out.write("mapping-app-write".getBytes(StandardCharsets.UTF_8));
                }
                Log.i("YGSharedProbe", "MAPPING_APP_PASS uid=" + android.os.Process.myUid());
                finish();
                return;
            }
            if ("document_pick".equals(providerTest)) {
                android.content.Intent picker = new android.content.Intent(android.content.Intent.ACTION_OPEN_DOCUMENT);
                picker.addCategory(android.content.Intent.CATEGORY_OPENABLE);
                String mime = getIntent().getStringExtra("picker_mime");
                picker.setType(mime == null ? "text/plain" : mime);
                picker.putExtra(android.provider.DocumentsContract.EXTRA_INITIAL_URI,
                        Uri.parse(getIntent().getStringExtra("initial_uri")));
                startActivityForResult(picker, 71);
                return;
            }
            if (providerTest != null) {
                runProviderTest(providerTest);
                finish();
                return;
            }
            File shared = new File("/storage/emulated/0/ShareSource");
            if (!shared.isDirectory() && !shared.mkdir()) throw new IllegalStateException("mkdir failed");
            if (getIntent().getBooleanExtra("verify_consumer", false)) {
                String content = new String(Files.readAllBytes(new File(shared, "consumer-rw-proof.txt").toPath()), StandardCharsets.UTF_8);
                if (!"consumer-created".equals(content)) throw new IllegalStateException("unexpected content");
                Log.i("YGSharedProbe", "OWNER READ PASS");
                finish();
                return;
            }
            try (FileOutputStream out = new FileOutputStream(new File(shared, getIntent().getBooleanExtra("later", false) ? "owner-later.txt" : "owner.txt"))) {
                out.write("owner-created".getBytes(java.nio.charset.StandardCharsets.UTF_8));
            }
            Log.i("YGSharedProbe", "OWNER PASS");
        } catch (Exception error) { Log.e("YGSharedProbe", "OWNER FAIL", error); }
        finish();
    }

    @Override protected void onActivityResult(int requestCode, int resultCode, android.content.Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != 71) return;
        try {
            if (resultCode != RESULT_OK || data == null) throw new IllegalStateException("picker cancelled");
            Uri uri = data.getData();
            if ("document_tree".equals(getIntent().getStringExtra("provider_test"))) {
                if (getIntent().getBooleanExtra("tree_path_test", false)) {
                    android.provider.DocumentsContract.Path path = android.provider.DocumentsContract.findDocumentPath(getContentResolver(),
                            android.provider.DocumentsContract.buildDocumentUriUsingTree(uri, android.provider.DocumentsContract.getTreeDocumentId(uri)));
                    if (path == null || path.getPath().isEmpty()) throw new IllegalStateException("missing document tree path");
                    Log.i("YGProviderProbe", "SAF_TREE_PATH_PASS uri=" + uri + " path=" + path.getPath());
                    return;
                }
                if (getIntent().getBooleanExtra("document_operations", false)) {
                    runDocumentOperations(uri);
                    return;
                }
                if (getIntent().getBooleanExtra("document_mutation", false)) {
                    String parent = android.provider.DocumentsContract.getTreeDocumentId(uri);
                    if (!parent.equals("raw:/storage/emulated/0/Download/YGListProbe")) throw new IllegalStateException("unexpected mutation fixture tree");
                    String directory = getIntent().getStringExtra("mutation_dir");
                    if (directory == null) directory = "Other";
                    if (!directory.equals("Allowed") && !directory.equals("Other")) throw new IllegalStateException("unexpected mutation target");
                    Uri target = android.provider.DocumentsContract.buildDocumentUriUsingTree(uri, parent + "/" + directory);
                    Uri created = null;
                    try {
                        created = android.provider.DocumentsContract.createDocument(getContentResolver(), target,
                                "text/plain", "yg-saf-mutation-probe-" + System.nanoTime() + ".txt");
                        if (created == null) throw new IllegalStateException("create returned null");
                        Log.i("YGProviderProbe", "SAF_CREATE_ALLOWED uri=" + created);
                    } catch (SecurityException denied) {
                        Log.i("YGProviderProbe", "SAF_CREATE_DENIED reason=" + denied.getMessage());
                    } finally {
                        if (created != null) Log.i("YGProviderProbe", "SAF_CREATE_CLEANUP=" + android.provider.DocumentsContract.deleteDocument(getContentResolver(), created));
                    }
                    return;
                }
                Uri listing = android.provider.DocumentsContract.buildChildDocumentsUriUsingTree(uri,
                        android.provider.DocumentsContract.getTreeDocumentId(uri));
                getIntent().putExtra("uri", listing.toString());
                runProviderTest("document_listing");
                if (getIntent().getBooleanExtra("list_recent", false)) {
                    getIntent().putExtra("uri", "content://com.android.providers.downloads.documents/root/root/recent");
                    runProviderTest("document_listing");
                }
                if (getIntent().getBooleanExtra("list_search", false)) {
                    String query = getIntent().getStringExtra("search_query");
                    getIntent().putExtra("uri", "content://com.android.providers.downloads.documents/root/downloads/search?query="
                            + android.net.Uri.encode(query == null ? "" : query));
                    runProviderTest("document_listing");
                }
                if (getIntent().getBooleanExtra("list_children", false)) {
                    String parent = android.provider.DocumentsContract.getTreeDocumentId(uri);
                    for (String child : new String[] {"Allowed", "Other"}) {
                        Uri childListing = android.provider.DocumentsContract.buildChildDocumentsUriUsingTree(uri, parent + "/" + child);
                        getIntent().putExtra("uri", childListing.toString());
                        runProviderTest("document_listing");
                    }
                }
                return;
            }
            if (getIntent().getBooleanExtra("document_item_mutation", false)) {
                String expectedName = getIntent().getStringExtra("expected_name");
                String documentId = android.provider.DocumentsContract.getDocumentId(uri);
                boolean msf = documentId.startsWith("msf:");
                boolean media = "com.android.providers.media.documents".equals(uri.getAuthority()) && documentId.matches("image:[0-9]+");
                boolean external = "com.android.externalstorage.documents".equals(uri.getAuthority());
                boolean numeric = external || media || msf || expectedName.matches("yg-numeric-doc-[a-f0-9]{12}\\.bin");
                if (external) {
                    if (expectedName == null || !expectedName.matches("yg-external-doc-[a-f0-9]{12}\\.bin") ||
                            !documentId.matches("primary:Download/YGExternalDoc-[a-f0-9]{12}/(Allowed|Other)/" + expectedName.replace(".", "\\."))) throw new IllegalStateException("unexpected external fixture");
                } else if (media) {
                    if (expectedName == null || !expectedName.matches("yg-media-doc-[a-f0-9]{12}\\.png")) throw new IllegalStateException("unexpected media fixture name");
                } else if (msf) {
                    if (expectedName == null || !expectedName.matches("yg-msf-doc-[a-f0-9]{12}\\.txt")) throw new IllegalStateException("unexpected item fixture name");
                } else if (numeric && (expectedName == null || !expectedName.matches("yg-numeric-doc-[a-f0-9]{12}\\.bin"))) {
                    throw new IllegalStateException("unexpected item fixture name");
                } else if (!numeric) throw new IllegalStateException("expected item grant, got " + uri);
                if (!media && !external) try (android.database.Cursor cursor = getContentResolver().query(uri, new String[] {"_display_name"}, null, null, null)) {
                    if (cursor == null || cursor.getCount() != 1 || !cursor.moveToFirst() || !expectedName.equals(cursor.getString(0))) throw new IllegalStateException("unexpected granted fixture");
                }
                String action = getIntent().getStringExtra("mutation_action");
                if (numeric) {
                    boolean deleted = android.provider.DocumentsContract.deleteDocument(getContentResolver(), uri);
                    if (deleted) Log.i("YGProviderProbe", (external ? "EXTERNAL_DOCUMENT_DELETE_PASS" : media ? "MEDIA_DOCUMENT_DELETE_PASS" : "NUMERIC_DELETE_PASS") + " source=" + uri);
                    else throw new IllegalStateException("numeric delete returned false");
                } else if ("rename".equals(action)) {
                    Uri renamed = android.provider.DocumentsContract.renameDocument(getContentResolver(), uri, expectedName.replace(".txt", "-renamed.txt"));
                    if (renamed == null) throw new IllegalStateException("msf rename returned null");
                    Log.i("YGProviderProbe", "MSF_RENAME_PASS source=" + uri + " result=" + renamed);
                    if (!android.provider.DocumentsContract.deleteDocument(getContentResolver(), renamed)) throw new IllegalStateException("renamed fixture cleanup failed");
                } else if ("delete".equals(action)) {
                    if (!android.provider.DocumentsContract.deleteDocument(getContentResolver(), uri)) throw new IllegalStateException("msf delete failed");
                    Log.i("YGProviderProbe", "MSF_DELETE_PASS source=" + uri);
                } else throw new IllegalStateException("unexpected item mutation");
                return;
            }
            if (getIntent().getBooleanExtra("document_stress", false)) {
                getIntent().putExtra("uri", uri.toString());
                getIntent().putExtra("list_stress", true);
                runProviderTest("document_listing");
            }
            if (getIntent().getBooleanExtra("document_cancel", false)) runDocumentCancellation(uri);
            if (getIntent().getBooleanExtra("document_query", false)) {
                try (android.database.Cursor cursor = getContentResolver().query(uri,
                        new String[] {"_display_name", "_size"}, null, null, null)) {
                    if (cursor == null || cursor.getCount() != 1 || !cursor.moveToFirst()) throw new IllegalStateException("missing document metadata");
                    Log.i("YGProviderProbe", "DOCUMENT_PICK_QUERY_ALLOWED name=" + cursor.getString(0) + " size=" + cursor.getLong(1));
                }
            }
            String mode = getIntent().getStringExtra("open_mode");
            try (android.os.ParcelFileDescriptor fd = getContentResolver().openFileDescriptor(uri, mode == null ? "r" : mode)) {
                if (fd == null) throw new IllegalStateException("missing document descriptor");
                Log.i("YGProviderProbe", "DOCUMENT_PICK_OPEN_ALLOWED uri=" + uri);
            }
        } catch (Exception error) {
            Log.i("YGProviderProbe", "DOCUMENT_PICK_OPEN_FAILED type=" + error.getClass().getSimpleName() + " reason=" + error.getMessage());
        }
        finish();
    }

    private void runBatchCrud(Uri collection, ContentValues row, String column, String value) throws Exception {
        if ("media".equals(collection.getAuthority()) && !getIntent().getBooleanExtra("collection_probe", false)) {
            Uri inserted = getContentResolver().insert(collection, row);
            if (inserted == null) throw new IllegalStateException("missing media fixture");
            Uri item = inserted;
            boolean deleted = false;
            try {
                java.util.ArrayList<android.content.ContentProviderOperation> itemOperations = new java.util.ArrayList<>();
                itemOperations.add(android.content.ContentProviderOperation.newUpdate(item)
                        .withValue(column, value).withExpectedCount(1).build());
                itemOperations.add(android.content.ContentProviderOperation.newAssertQuery(item)
                        .withValue(column, value).withExpectedCount(1).build());
                itemOperations.add(android.content.ContentProviderOperation.newDelete(item).withExpectedCount(1).build());
                android.content.ContentProviderResult[] results = getContentResolver().applyBatch("media", itemOperations);
                deleted = Integer.valueOf(1).equals(results[2].count);
                Log.i("YGProviderProbe", "BATCH_CRUD authority=media uri=" + inserted + " update=" + results[0].count
                        + " assert=" + results[1].count + " delete=" + results[2].count);
            } finally {
                if (!deleted) Log.i("YGProviderProbe", "BATCH_CRUD_MEDIA_CLEANUP=" + getContentResolver().delete(item, null, null));
            }
            return;
        }
        java.util.ArrayList<android.content.ContentProviderOperation> operations = new java.util.ArrayList<>();
        operations.add(android.content.ContentProviderOperation.newInsert(collection).withValues(row).build());
        operations.add(android.content.ContentProviderOperation.newUpdate(collection)
                .withValue(column, value).withSelection("_id=?", new String[] {"0"})
                .withSelectionBackReference(0, 0).withExpectedCount(1).build());
        operations.add(android.content.ContentProviderOperation.newAssertQuery(collection)
                .withValue(column, value).withSelection("_id=?", new String[] {"0"})
                .withSelectionBackReference(0, 0).withExpectedCount(1).build());
        operations.add(android.content.ContentProviderOperation.newDelete(collection)
                .withSelection("_id=?", new String[] {"0"})
                .withSelectionBackReference(0, 0).withExpectedCount(1).build());
        android.content.ContentProviderResult[] results = getContentResolver().applyBatch(collection.getAuthority(), operations);
        Log.i("YGProviderProbe", "BATCH_CRUD authority=" + collection.getAuthority() + " uri=" + results[0].uri
                + " update=" + results[1].count + " assert=" + results[2].count + " delete=" + results[3].count);
        try (android.database.Cursor cursor = getContentResolver().query(results[0].uri,
                new String[] {"_id"}, null, null, null)) {
            int count = cursor == null ? -1 : cursor.getCount();
            Log.i("YGProviderProbe", "BATCH_CRUD_REMAINING=" + count);
            if (count != 0) throw new IllegalStateException("batch did not delete its fixture");
        }
    }

    private void runDocumentOperations(Uri tree) throws Exception {
        String parent = android.provider.DocumentsContract.getTreeDocumentId(tree);
        String token = getIntent().getStringExtra("operation_token");
        boolean external = "com.android.externalstorage.documents".equals(tree.getAuthority());
        if (!(external ? parent.equals("primary:Download/YGExternalTree-" + token) : parent.equals("raw:/storage/emulated/0/Download/YGListProbe")) || token == null || !token.matches("[a-f0-9]{12}")) throw new IllegalStateException("unexpected operation fixture");
        String name = "saf-op-" + token;
        Uri allowedParent = android.provider.DocumentsContract.buildDocumentUriUsingTree(tree, parent + "/Allowed");
        Uri outsideParent = android.provider.DocumentsContract.buildDocumentUriUsingTree(tree, parent + "/Other");
        Uri destination = android.provider.DocumentsContract.buildDocumentUriUsingTree(tree, parent + "/Allowed/Destination-" + token);
        Uri allowed = android.provider.DocumentsContract.buildDocumentUriUsingTree(tree, parent + "/Allowed/" + name + ".txt");
        Uri outside = android.provider.DocumentsContract.buildDocumentUriUsingTree(tree, parent + "/Other/" + name + ".txt");
        if (getIntent().getBooleanExtra("copy_only", false)) {
            Uri copied = null;
            try {
                copied = android.provider.DocumentsContract.copyDocument(getContentResolver(), allowed, destination);
                if (copied == null) throw new IllegalStateException("authorized copy returned null");
                try (java.io.InputStream input = getContentResolver().openInputStream(copied)) {
                    if (input == null) throw new IllegalStateException("copied file unavailable");
                    byte[] bytes = new byte[32];
                    int length = input.read(bytes);
                    if (!"saf-operation-content".equals(new String(bytes, 0, length, StandardCharsets.UTF_8))) throw new IllegalStateException("copied content changed");
                }
                Log.i("YGProviderProbe", "SAF_COPY_ALLOWED token=" + token);
            } catch (UnsupportedOperationException unsupported) {
                Log.i("YGProviderProbe", "SAF_COPY_SYSTEM_UNSUPPORTED token=" + token);
            } finally {
                if (copied != null && !android.provider.DocumentsContract.deleteDocument(getContentResolver(), copied)) throw new IllegalStateException("copied fixture cleanup failed");
            }
            return;
        }
        boolean denied = false;
        if (external) {
            try { android.provider.DocumentsContract.createDocument(getContentResolver(), outsideParent, "text/plain", name + ".created-outside.txt"); }
            catch (SecurityException expected) { denied = expected.getMessage().contains("Storage Isolation"); }
            if (!denied) throw new IllegalStateException("outside create was not blocked by module");
        }
        denied = false;
        try { android.provider.DocumentsContract.renameDocument(getContentResolver(), outside, name + ".denied.txt"); }
        catch (SecurityException expected) { denied = expected.getMessage().contains("Storage Isolation"); }
        if (!denied) throw new IllegalStateException("outside rename was not blocked by module");
        denied = false;
        try { android.provider.DocumentsContract.deleteDocument(getContentResolver(), outside); }
        catch (SecurityException expected) { denied = expected.getMessage().contains("Storage Isolation"); }
        if (!denied) throw new IllegalStateException("outside delete was not blocked by module");
        denied = false;
        try { android.provider.DocumentsContract.moveDocument(getContentResolver(), allowed, allowedParent, outsideParent); }
        catch (SecurityException expected) { denied = expected.getMessage().contains("Storage Isolation"); }
        if (!denied) throw new IllegalStateException("outside move was not blocked by module");
        denied = false;
        try { android.provider.DocumentsContract.copyDocument(getContentResolver(), allowed, outsideParent); }
        catch (SecurityException expected) { denied = expected.getMessage().contains("Storage Isolation"); }
        if (!denied) throw new IllegalStateException("outside copy was not blocked by module");
        Log.i("YGProviderProbe", "SAF_OPERATIONS_DENIED rename delete move copy");
        Uri renamed = android.provider.DocumentsContract.renameDocument(getContentResolver(), allowed, name + ".renamed.txt");
        if (renamed == null) throw new IllegalStateException("authorized rename returned null");
        Uri moved = android.provider.DocumentsContract.moveDocument(getContentResolver(), renamed, allowedParent, destination);
        if (moved == null) throw new IllegalStateException("authorized move returned null");
        try (java.io.InputStream input = getContentResolver().openInputStream(moved)) {
            if (input == null) throw new IllegalStateException("moved file unavailable");
            byte[] bytes = new byte[32];
            int length = input.read(bytes);
            if (!"saf-operation-content".equals(new String(bytes, 0, length, StandardCharsets.UTF_8))) throw new IllegalStateException("moved content changed");
        }
        if (!android.provider.DocumentsContract.deleteDocument(getContentResolver(), moved)) throw new IllegalStateException("authorized delete failed");
        if (external) {
            Uri created = android.provider.DocumentsContract.createDocument(getContentResolver(), destination, "text/plain", name + ".created.txt");
            if (created == null) throw new IllegalStateException("authorized create returned null");
            try (OutputStream output = getContentResolver().openOutputStream(created)) {
                if (output == null) throw new IllegalStateException("created document not writable");
                output.write("external-created".getBytes(StandardCharsets.UTF_8));
            }
            if (!android.provider.DocumentsContract.deleteDocument(getContentResolver(), created)) throw new IllegalStateException("created fixture cleanup failed");
            Log.i("YGProviderProbe", "EXTERNAL_CREATE_WRITE_DELETE_PASS token=" + token);
        }
        Log.i("YGProviderProbe", "SAF_OPERATIONS_ALLOWED rename move read delete token=" + token);
    }

    private void runDocumentCancellation(Uri listing) throws Exception {
        int before = new File("/proc/self/fd").list().length;
        for (int attempt = 0; attempt < 8; attempt++) {
            android.os.CancellationSignal signal = new android.os.CancellationSignal();
            java.util.concurrent.atomic.AtomicReference<Throwable> failure = new java.util.concurrent.atomic.AtomicReference<>();
            Thread query = new Thread(() -> {
                try (android.database.Cursor cursor = getContentResolver().query(listing,
                        new String[] {"_display_name"}, new Bundle(), signal)) {
                    if (cursor == null) throw new IllegalStateException("null cancellation cursor");
                    if (cursor.getColumnCount() != 1 || cursor.getColumnIndex("document_id") != -1) throw new IllegalStateException("cancellation projection changed");
                    cursor.getCount();
                } catch (Throwable error) { failure.set(error); }
            }, "yg-cancel-query");
            query.start();
            boolean observed = false;
            String lastStack = "";
            long deadline = android.os.SystemClock.uptimeMillis() + 4000;
            while (query.isAlive() && android.os.SystemClock.uptimeMillis() < deadline) {
                boolean binder = false, providerQuery = false;
                StackTraceElement[] stack = query.getStackTrace();
                lastStack = java.util.Arrays.toString(stack);
                for (StackTraceElement frame : stack) {
                    binder |= frame.getClassName().equals("android.os.BinderProxy") && frame.getMethodName().equals("transactNative");
                    providerQuery |= frame.getClassName().equals("android.content.ContentProviderProxy") && frame.getMethodName().equals("query");
                }
                if (binder && providerQuery) { observed = true; signal.cancel(); break; }
                Thread.sleep(1);
            }
            if (query.isAlive()) signal.cancel();
            query.join(5000);
            if (query.isAlive()) throw new IllegalStateException("cancelled query did not finish");
            Throwable error = failure.get();
            Log.i("YGProviderProbe", "DOCUMENT_CANCEL_ATTEMPT observed=" + observed + " error=" + error + " stack=" + lastStack);
            if (observed && (error == null || error instanceof android.os.OperationCanceledException)) {
                int after = new File("/proc/self/fd").list().length;
                if (after > before + 4) throw new IllegalStateException("cancelled cursor descriptor leak");
                Log.i("YGProviderProbe", (error == null ? "DOCUMENT_INFLIGHT_CANCEL_RETURNED" : "DOCUMENT_INFLIGHT_CANCEL_PASS") + " observedBinder=true attempt=" + attempt + " fd=" + before + "->" + after);
                return;
            }
            if (error != null && !(error instanceof android.os.OperationCanceledException)) throw new IllegalStateException("query failed before cancellation", error);
        }
        throw new IllegalStateException("no observed in-flight query cancellation; not counted as pass");
    }

    private void runProviderTest(String test) {
        try {
            if ("document_listing".equals(test)) {
                Uri listing = Uri.parse(getIntent().getStringExtra("uri"));
                Log.i("YGProviderProbe", "DOCUMENT_LIST_URI=" + listing);
                if (getIntent().getBooleanExtra("list_cancel", false)) {
                    runDocumentCancellation(listing);
                    return;
                }
                try (android.database.Cursor cursor = getContentResolver().query(listing,
                        new String[] {"_display_name"}, null, null, "_display_name DESC")) {
                    if (cursor == null) throw new IllegalStateException("null listing");
                    if (cursor.getColumnCount() != 1 || cursor.getColumnIndex("document_id") != -1) throw new IllegalStateException("internal projection exposed");
                    Log.i("YGProviderProbe", "DOCUMENT_LIST_COUNT=" + cursor.getCount());
                    while (cursor.moveToNext()) Log.i("YGProviderProbe", "DOCUMENT_LIST_ROW=" + cursor.getString(0));
                    if (getIntent().getBooleanExtra("list_notify", false)
                            && android.provider.DocumentsContract.getDocumentId(listing).endsWith("/Allowed")) {
                        java.util.concurrent.CountDownLatch changed = new java.util.concurrent.CountDownLatch(1);
                        android.database.ContentObserver observer = new android.database.ContentObserver(null) {
                            @Override public void onChange(boolean selfChange) { changed.countDown(); }
                        };
                        cursor.registerContentObserver(observer);
                        try {
                            int before = cursor.getCount();
                            Log.i("YGProviderProbe", "DOCUMENT_NOTIFY_READY count=" + before);
                            if (!changed.await(15, java.util.concurrent.TimeUnit.SECONDS)) throw new IllegalStateException("document notification timed out");
                            boolean requeried = cursor.requery();
                            Log.i("YGProviderProbe", "DOCUMENT_NOTIFY_REQUERY result=" + requeried + " count=" + cursor.getCount());
                            try (android.database.Cursor refreshed = getContentResolver().query(listing,
                                    new String[] {"_display_name"}, null, null, null)) {
                                if (refreshed == null || refreshed.getCount() != before + 1) throw new IllegalStateException("fresh query did not refresh notified rows");
                                Log.i("YGProviderProbe", "DOCUMENT_NOTIFY_PASS count=" + refreshed.getCount());
                            }
                        } finally { cursor.unregisterContentObserver(observer); }
                    }
                }
                if (getIntent().getBooleanExtra("list_stress", false)) {
                    android.os.CancellationSignal cancelled = new android.os.CancellationSignal();
                    cancelled.cancel();
                    boolean rejected = false;
                    try (android.database.Cursor ignored = getContentResolver().query(listing,
                            new String[] {"_display_name"}, new Bundle(), cancelled)) {
                        throw new IllegalStateException("cancelled query returned");
                    } catch (android.os.OperationCanceledException expected) { rejected = true; }
                    if (!rejected) throw new IllegalStateException("cancellation lost");
                    int before = new File("/proc/self/fd").list().length;
                    int count = -1;
                    for (int i = 0; i < 24; i++) {
                        String[] projection = i % 2 == 0 ? new String[] {"_display_name"} : new String[] {"_display_name", "_size"};
                        android.os.CancellationSignal signal = new android.os.CancellationSignal();
                        try (android.database.Cursor cursor = getContentResolver().query(listing, projection, new Bundle(), signal)) {
                            if (cursor == null || cursor.getColumnCount() != projection.length || cursor.getColumnIndex("document_id") != -1) throw new IllegalStateException("stress projection changed");
                            if (count < 0) count = cursor.getCount();
                            if (cursor.getCount() != count) throw new IllegalStateException("stress row count changed");
                            if (i % 6 == 0 && (!cursor.requery() || cursor.getCount() != count)) throw new IllegalStateException("remote requery failed");
                            while (cursor.moveToNext()) cursor.getString(0);
                        }
                    }
                    int after = new File("/proc/self/fd").list().length;
                    if (after > before + 4) throw new IllegalStateException("cursor descriptor leak: " + before + " -> " + after);
                    Log.i("YGProviderProbe", "DOCUMENT_LIST_STRESS_PASS loops=24 rows=" + count + " fd=" + before + "->" + after + " precancel=true requery=true");
                }
                return;
            }
            if ("document_cursor_test".equals(test)) {
                android.database.MatrixCursor roots = new android.database.MatrixCursor(new String[] {"root_id", "document_id"});
                roots.addRow(new Object[] {"primary", "primary:"});
                roots.addRow(new Object[] {"ABCD-1234", "ABCD-1234:"});
                try (com.yg.storageisolation.zygisk.DocumentCursor filteredRoots = new com.yg.storageisolation.zygisk.DocumentCursor(
                        roots, null, (id, mime) -> "primary:".equals(id) && "vnd.android.document/directory".equals(mime))) {
                    if (filteredRoots.getCount() != 1 || filteredRoots.getColumnCount() != 2 ||
                            filteredRoots.getColumnIndex("mime_type") != -1 || !filteredRoots.moveToFirst() ||
                            !"primary".equals(filteredRoots.getString(0))) throw new IllegalStateException("default root projection failed");
                }
                Log.i("YGProviderProbe", "DOCUMENT_ROOT_CURSOR_PASS defaultProjection=true");
                class NotifyingMatrixCursor extends android.database.MatrixCursor {
                    NotifyingMatrixCursor(String[] columnNames) { super(columnNames); }
                    @SuppressWarnings("unused") public void notifyChanged() { onChange(false); }
                }
                NotifyingMatrixCursor source = new NotifyingMatrixCursor(
                        new String[] {"document_id", "mime_type", "name", "amount", "optional", "blob"});
                source.addRow(new Object[] {"keep_c", "text/plain", "first", 7L, null, new byte[] {1, 2}});
                source.addRow(new Object[] {"deny_b", "text/plain", "hidden", 99L, "secret", new byte[] {9}});
                source.addRow(new Object[] {"keep_a", "text/plain", "second", 5L, "present", new byte[] {3}});
                source.addRow(new Object[] {null, "text/plain", "no identity", 100L, null, null});
                Bundle extras = new Bundle();
                extras.putString("probe", "preserved");
                source.setExtras(extras);
                com.yg.storageisolation.zygisk.DocumentCursor filtered = new com.yg.storageisolation.zygisk.DocumentCursor(
                        source, new String[] {"name", "amount", "optional", "blob"}, (id, mime) -> id.startsWith("keep_"));
                try {
                    if (filtered.getCount() != 2 || filtered.getColumnCount() != 4 || filtered.getColumnIndex("document_id") != -1) throw new IllegalStateException("row/column filtering failed");
                    if (!filtered.moveToFirst() || !"first".equals(filtered.getString(0)) || filtered.getLong(1) != 7
                            || !filtered.isNull(2) || filtered.getBlob(3)[1] != 2) throw new IllegalStateException("first row corrupted");
                    if (!filtered.moveToNext() || !"second".equals(filtered.getString(0)) || filtered.getType(1) != android.database.Cursor.FIELD_TYPE_INTEGER) throw new IllegalStateException("order/type corrupted");
                    if (filtered.moveToNext() || !filtered.moveToPrevious() || filtered.getPosition() != 1) throw new IllegalStateException("logical cursor position corrupted");
                    if (filtered.getWindow() != null) throw new IllegalStateException("unfiltered source window exposed");
                    try (android.database.CursorWindow window = new android.database.CursorWindow("filtered-test")) {
                        filtered.fillWindow(0, window);
                        if (window.getNumRows() != 2 || !"second".equals(window.getString(1, 0)) || window.getLong(0, 1) != 7) throw new IllegalStateException("cross-process window corrupted");
                    }
                    if (!"preserved".equals(filtered.getExtras().getString("probe"))) throw new IllegalStateException("extras lost");
                    final int[] changes = {0};
                    android.database.ContentObserver observer = new android.database.ContentObserver(null) {
                        @Override public void onChange(boolean selfChange) { changes[0]++; }
                    };
                filtered.registerContentObserver(observer);
                source.notifyChanged();
                    filtered.unregisterContentObserver(observer);
                    if (changes[0] != 1) throw new IllegalStateException("notification lost");
                    source.addRow(new Object[] {"keep_new", "text/plain", "third", 3L, null, null});
                    if (!filtered.requery() || filtered.getCount() != 3 || !filtered.moveToLast() || !"third".equals(filtered.getString(0))) throw new IllegalStateException("requery failed");
                } finally { filtered.close(); }
                if (!source.isClosed()) throw new IllegalStateException("source cursor leaked");
                Log.i("YGProviderProbe", "DOCUMENT_CURSOR_PASS rows projection order types null blob window notification requery close");
                return;
            }
            if ("download_document_seed".equals(test)) {
                ContentValues row = new ContentValues();
                String name = "yg-msf-doc-" + System.nanoTime() + ".txt";
                String requested = getIntent().getStringExtra("display_name");
                if (requested != null) {
                    if (!requested.matches("yg-msf-doc-[a-f0-9]{12}\\.txt")) throw new IllegalStateException("unexpected seed name");
                    name = requested;
                }
                row.put("_display_name", name);
                row.put("mime_type", "text/plain");
                String directory = getIntent().getStringExtra("document_dir");
                row.put("relative_path", directory == null ? "Download/YGProvider" : directory);
                row.put("is_pending", 1);
                Uri inserted = getContentResolver().insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, row);
                if (inserted == null) throw new IllegalStateException("missing download document fixture");
                try (OutputStream output = getContentResolver().openOutputStream(inserted)) {
                    if (output == null) throw new IllegalStateException("missing fixture stream");
                    output.write("yg-msf-document-test".getBytes(StandardCharsets.UTF_8));
                }
                ContentValues ready = new ContentValues();
                ready.put("is_pending", 0);
                if (getContentResolver().update(inserted, ready, null, null) != 1) throw new IllegalStateException("fixture not published");
                Log.i("YGProviderProbe", "DOCUMENT_MSF_SEED uri=" + inserted + " name=" + name);
                return;
            }
            if ("download_document_cleanup".equals(test)) {
                Uri item = Uri.parse(getIntent().getStringExtra("uri"));
                try (android.database.Cursor cursor = getContentResolver().query(item,
                        new String[] {"_display_name", "relative_path"}, null, null, null)) {
                    if (cursor == null || cursor.getCount() != 1 || !cursor.moveToFirst()
                            || !cursor.getString(0).startsWith("yg-msf-doc-")
                            || !("Download/YGProvider/".equals(cursor.getString(1)) || "Download/".equals(cursor.getString(1)))) throw new IllegalStateException("unexpected download document fixture");
                }
                Log.i("YGProviderProbe", "DOCUMENT_MSF_CLEANUP=" + getContentResolver().delete(item, null, null));
                return;
            }
            if ("media_guard_seed".equals(test)) {
                ContentValues row = new ContentValues();
                row.put("_display_name", "yg-guard-" + System.nanoTime() + ".png");
                row.put("mime_type", "image/png");
                row.put("relative_path", "Pictures/YGGuardOutside");
                row.put("is_pending", 1);
                Uri inserted = getContentResolver().insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, row);
                Log.i("YGProviderProbe", "GUARD_SEED uri=" + inserted + " name=" + row.getAsString("_display_name"));
                return;
            }
            if ("media_guard_batch".equals(test) || "download_guard_batch".equals(test)) {
                Uri item = Uri.parse(getIntent().getStringExtra("uri"));
                if ("media".equals(item.getAuthority())) item = MediaStore.setIncludePending(item);
                java.util.ArrayList<android.content.ContentProviderOperation> operations = new java.util.ArrayList<>();
                operations.add(android.content.ContentProviderOperation.newUpdate(item).withValue("title", "yg-guard-mutated").build());
                operations.add(android.content.ContentProviderOperation.newDelete(item).build());
                android.content.ContentProviderResult[] results = getContentResolver().applyBatch(item.getAuthority(), operations);
                Log.i("YGProviderProbe", "GUARD_BATCH update=" + results[0].count + " delete=" + results[1].count);
                return;
            }
            if ("download_guard_verify_cleanup".equals(test)) {
                Uri item = Uri.parse(getIntent().getStringExtra("uri"));
                try (android.database.Cursor cursor = getContentResolver().query(item,
                        new String[] {"hint", "title"}, null, null, null)) {
                    if (cursor == null || cursor.getCount() != 1 || !cursor.moveToFirst()) throw new IllegalStateException("download guard was deleted");
                    String hint = cursor.getString(0);
                    if (hint == null || !hint.startsWith("file:///storage/emulated/0/Download/YGGuardOutside/yg-provider-")) throw new IllegalStateException("unexpected download guard");
                    if (!"Storage Isolation provider test".equals(cursor.getString(1))) throw new IllegalStateException("download guard was modified");
                    Log.i("YGProviderProbe", "DOWNLOAD_GUARD_UNCHANGED hint=" + hint);
                }
                Log.i("YGProviderProbe", "DOWNLOAD_GUARD_CLEANUP=" + ((DownloadManager) getSystemService(DOWNLOAD_SERVICE)).remove(Long.parseLong(item.getLastPathSegment())));
                return;
            }
            if ("media_guard_verify_cleanup".equals(test)) {
                Uri item = MediaStore.setIncludePending(Uri.parse(getIntent().getStringExtra("uri")));
                try (android.database.Cursor cursor = getContentResolver().query(item,
                        new String[] {"_display_name", "relative_path", "title"}, null, null, null)) {
                    if (cursor == null || cursor.getCount() != 1 || !cursor.moveToFirst()) throw new IllegalStateException("guard record was deleted");
                    String name = cursor.getString(0);
                    if (!name.startsWith("yg-guard-") || !"Pictures/YGGuardOutside/".equals(cursor.getString(1))) throw new IllegalStateException("unexpected guard fixture");
                    if ("yg-guard-mutated".equals(cursor.getString(2))) throw new IllegalStateException("guard record was changed");
                    Log.i("YGProviderProbe", "GUARD_UNCHANGED name=" + name + " path=" + cursor.getString(1));
                }
                Log.i("YGProviderProbe", "GUARD_CLEANUP=" + getContentResolver().delete(item, null, null));
                return;
            }
            if ("provider_empty_batch".equals(test)) {
                for (String authority : new String[] {"media", "downloads"}) {
                    android.content.ContentProviderResult[] results = getContentResolver().applyBatch(authority, new java.util.ArrayList<>());
                    Log.i("YGProviderProbe", "EMPTY_BATCH authority=" + authority + " count=" + results.length);
                    if (results.length != 0) throw new IllegalStateException("unexpected empty batch result");
                }
                return;
            }
            if ("media_batch_crud".equals(test)) {
                ContentValues row = new ContentValues();
                row.put("_display_name", "yg-batch-crud-" + System.nanoTime() + ".png");
                row.put("mime_type", "image/png");
                row.put("relative_path", "Pictures/YGProvider");
                row.put("is_pending", 1);
                runBatchCrud(MediaStore.setIncludePending(MediaStore.Images.Media.EXTERNAL_CONTENT_URI), row,
                        "title", "yg-batch-crud-updated-" + System.nanoTime());
                return;
            }
            if ("media_delete_fixture".equals(test)) {
                Uri uri = Uri.parse(getIntent().getStringExtra("uri"));
                try (android.database.Cursor cursor = getContentResolver().query(
                        MediaStore.setIncludePending(uri), new String[] {"_display_name"}, null, null, null)) {
                    if (cursor == null || !cursor.moveToFirst()) throw new IllegalStateException("fixture not found");
                    String name = cursor.getString(0);
                    if (!"yg-bulk-20261120-a_0.png".equals(name) && !"yg-bulk-20261120-a_1.png".equals(name)) {
                        throw new IllegalArgumentException("not a bulk test fixture");
                    }
                }
                Log.i("YGProviderProbe", "FIXTURE_DELETED count=" + getContentResolver().delete(uri, null, null));
                return;
            }
            if ("media_query".equals(test) || "download_query".equals(test)) {
                boolean media = "media_query".equals(test);
                String prefix = media ? "MEDIA" : "DOWNLOAD";
                String namePrefix = getIntent().getStringExtra("query_prefix");
                try (android.database.Cursor cursor = getContentResolver().query(
                        media ? MediaStore.Images.Media.EXTERNAL_CONTENT_URI : Uri.parse("content://downloads/my_downloads"),
                        new String[] { MediaStore.Images.Media._ID, media ? MediaStore.Images.Media.RELATIVE_PATH : "_data" },
                        namePrefix == null ? getIntent().getStringExtra("query_selection") : "_display_name LIKE ?",
                        namePrefix == null ? null : new String[] {namePrefix + "%"},
                        MediaStore.Images.Media._ID + " DESC")) {
                    Log.i("YGProviderProbe", prefix + "_QUERY_ALLOWED rows="
                            + (cursor == null ? -1 : cursor.getCount()));
                    if (cursor != null) while (cursor.moveToNext()) {
                        Log.i("YGProviderProbe", prefix + "_QUERY_ROW id=" + cursor.getLong(0) + " path=" + cursor.getString(1));
                    }
                } catch (SecurityException error) {
                    Log.i("YGProviderProbe", prefix + "_QUERY_BLOCKED");
                }
                return;
            }
            if ("download_apply_batch".equals(test) || "download_bulk_insert".equals(test) || "download_batch_crud".equals(test)) {
                Uri collection = Uri.parse("content://downloads/my_downloads");
                String destination = getIntent().getStringExtra("download_uri");
                if (destination == null) destination = "file:///storage/emulated/0/Movies/YGBatchProbe/yg-download-batch-" + System.nanoTime() + ".bin";
                ContentValues row = new ContentValues();
                row.put("uri", "http://127.0.0.1:9/yg-batch-probe");
                row.put("is_public_api", true);
                row.put("notificationpackage", getPackageName());
                row.put("destination", 4);
                row.put("hint", destination);
                row.put("visibility", 0);
                row.put("allow_roaming", true);
                row.put("allow_metered", true);
                row.put("flags", 0);
                row.put("allowed_network_types", 0); // Queue only; never download a payload.
                if ("download_batch_crud".equals(test)) {
                    runBatchCrud(collection, row, "title", "yg-download-crud-" + System.nanoTime());
                    return;
                }
                if ("download_bulk_insert".equals(test)) {
                    String title = "yg-download-bulk-" + System.nanoTime();
                    row.put("title", title);
                    String mode = getIntent().getStringExtra("bulk_mode");
                    ContentValues[] rows = new ContentValues[] {row, new ContentValues(row)};
                    rows[1].put("hint", destination + ".second");
                    String second = getIntent().getStringExtra("second_download_uri");
                    if (second != null) rows[1].put("hint", second);
                    if ("empty".equals(mode)) rows = new ContentValues[0];
                    if ("null".equals(mode)) rows = null;
                    if ("null_row".equals(mode)) rows[1] = null;
                    try {
                        int count = getContentResolver().bulkInsert(collection, rows);
                        Log.i("YGProviderProbe", "DOWNLOAD_BULK_ALLOWED count=" + count + " title=" + title);
                    } finally {
                        java.util.ArrayList<Long> ids = new java.util.ArrayList<>();
                        try (android.database.Cursor cursor = getContentResolver().query(collection,
                                new String[] {"_id", "hint"}, "title=?", new String[] {title}, null)) {
                            if (cursor != null) while (cursor.moveToNext()) {
                                ids.add(cursor.getLong(0));
                                Log.i("YGProviderProbe", "DOWNLOAD_BULK_ROW id=" + cursor.getLong(0) + " hint=" + cursor.getString(1));
                            }
                        }
                        Log.i("YGProviderProbe", "DOWNLOAD_BULK_ROWS=" + ids.size());
                        for (Long id : ids) Log.i("YGProviderProbe", "DOWNLOAD_BULK_CLEANUP=" + ((DownloadManager) getSystemService(DOWNLOAD_SERVICE)).remove(id));
                    }
                    return;
                }
                java.util.ArrayList<android.content.ContentProviderOperation> operations = new java.util.ArrayList<>();
                operations.add(android.content.ContentProviderOperation.newInsert(collection).withValues(row).build());
                operations.add(android.content.ContentProviderOperation.newAssertQuery(collection)
                        .withSelection("_id=?", new String[] {"0"}).withSelectionBackReference(0, 0)
                        .withExpectedCount(1).build());
                android.content.ContentProviderResult[] results = getContentResolver().applyBatch("downloads", operations);
                Uri inserted = results[0].uri;
                Log.i("YGProviderProbe", "DOWNLOAD_BATCH_ALLOWED uri=" + inserted + " assertion=" + results[1].count);
                try (android.database.Cursor cursor = getContentResolver().query(inserted,
                        new String[] {"hint", "status"}, null, null, null)) {
                    if (cursor != null && cursor.moveToFirst()) Log.i("YGProviderProbe", "DOWNLOAD_BATCH_TARGET=" + cursor.getString(0) + " status=" + cursor.getInt(1));
                } finally {
                    Log.i("YGProviderProbe", "DOWNLOAD_BATCH_CLEANUP=" + ((DownloadManager) getSystemService(DOWNLOAD_SERVICE)).remove(Long.parseLong(inserted.getLastPathSegment())));
                }
                return;
            }
            if ("media_apply_batch".equals(test)) {
                java.util.ArrayList<android.content.ContentProviderOperation> operations = new java.util.ArrayList<>();
                String name = "yg-apply-batch-probe-" + System.nanoTime();
                String path = getIntent().getStringExtra("relative_path");
                operations.add(android.content.ContentProviderOperation.newInsert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI)
                        .withValue(MediaStore.Images.Media.DISPLAY_NAME, name + ".png")
                        .withValue(MediaStore.Images.Media.MIME_TYPE, "image/png")
                        .withValue(MediaStore.Images.Media.RELATIVE_PATH, path)
                        .withValue(MediaStore.Images.Media.IS_PENDING, 1).build());
                operations.add(android.content.ContentProviderOperation.newAssertQuery(MediaStore.setIncludePending(MediaStore.Images.Media.EXTERNAL_CONTENT_URI))
                        .withSelection("_id=?", new String[] {"0"})
                        .withSelectionBackReference(0, 0).withExpectedCount(getIntent().getIntExtra("batch_expected_count", 1))
                        .withExceptionAllowed(getIntent().getBooleanExtra("batch_allow_exception", false)).build());
                android.content.ContentProviderResult[] results = getContentResolver().applyBatch(MediaStore.AUTHORITY, operations);
                Uri inserted = results[0].uri;
                Log.i("YGProviderProbe", "MEDIA_BATCH_ALLOWED uri=" + inserted + " assertion=" + results[1].count + " exception=" + (results[1].exception != null));
                try (android.database.Cursor cursor = getContentResolver().query(MediaStore.setIncludePending(inserted),
                        new String[] {"relative_path"}, null, null, null)) {
                    if (cursor != null && cursor.moveToFirst()) Log.i("YGProviderProbe", "MEDIA_BATCH_PATH=" + cursor.getString(0));
                } finally {
                    Log.i("YGProviderProbe", "MEDIA_BATCH_CLEANUP=" + getContentResolver().delete(inserted, null, null));
                }
                return;
            }
            if ("media_bulk_insert".equals(test)) {
                String name = getIntent().getStringExtra("bulk_name");
                ContentValues[] rows = new ContentValues[2];
                for (int i = 0; i < rows.length; ++i) {
                    rows[i] = new ContentValues();
                    rows[i].put(MediaStore.Images.Media.DISPLAY_NAME, name + "_" + i + ".png");
                    rows[i].put(MediaStore.Images.Media.MIME_TYPE, "image/png");
                    rows[i].put(MediaStore.Images.Media.RELATIVE_PATH,
                            getIntent().getStringExtra(i == 0 ? "first_path" : "second_path"));
                    rows[i].put(MediaStore.Images.Media.IS_PENDING, 1);
                }
                int count = getContentResolver().bulkInsert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, rows);
                Log.i("YGProviderProbe", "MEDIA_BULK_ALLOWED count=" + count + " name=" + name);
                return;
            }
            if ("media_insert".equals(test) || "download_seed".equals(test)) {
                boolean downloadSeed = "download_seed".equals(test);
                String relativePath = getIntent().getStringExtra("relative_path");
                ContentValues values = new ContentValues();
                String displayName = getIntent().getStringExtra("display_name");
                values.put(MediaStore.Images.Media.DISPLAY_NAME, displayName == null ? "yg-provider-" + System.nanoTime() + ".png" : displayName);
                String mime = getIntent().getStringExtra("mime_type");
                values.put(MediaStore.Images.Media.MIME_TYPE, mime == null ? "image/png" : mime);
                values.put(MediaStore.Images.Media.RELATIVE_PATH, relativePath);
                values.put(MediaStore.Images.Media.IS_PENDING, 1);
                Uri inserted = getContentResolver().insert(
                        downloadSeed ? MediaStore.Downloads.EXTERNAL_CONTENT_URI : MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values);
                if (inserted == null) throw new IllegalStateException("media insert returned null");
                try (OutputStream out = getContentResolver().openOutputStream(inserted)) {
                    if (out == null) throw new IllegalStateException("media openOutputStream returned null");
                    if (getIntent().getBooleanExtra("real_png", false)) {
                        android.graphics.Bitmap image = android.graphics.Bitmap.createBitmap(1, 1, android.graphics.Bitmap.Config.ARGB_8888);
                        try {
                            if (!image.compress(android.graphics.Bitmap.CompressFormat.PNG, 100, out)) throw new IllegalStateException("PNG encoding failed");
                        } finally { image.recycle(); }
                    } else out.write("provider-write".getBytes(StandardCharsets.UTF_8));
                }
                ContentValues complete = new ContentValues();
                complete.put(MediaStore.Images.Media.IS_PENDING, 0);
                getContentResolver().update(inserted, complete, null, null);
                Log.i("YGProviderProbe", (downloadSeed ? "DOWNLOAD_SEED_ALLOWED" : "MEDIA_INSERT_ALLOWED") + " uri=" + inserted);
                if (downloadSeed && getIntent().getBooleanExtra("completed_download", false)) {
                    try (android.database.Cursor cursor = getContentResolver().query(inserted, new String[] {"_data", "_size"}, null, null, null)) {
                        if (cursor == null || !cursor.moveToFirst()) throw new IllegalStateException("missing completed download seed");
                        long id = ((DownloadManager) getSystemService(DOWNLOAD_SERVICE)).addCompletedDownload(displayName, displayName,
                                false, mime, cursor.getString(0), cursor.getLong(1), true);
                        Log.i("YGProviderProbe", "DOWNLOAD_COMPLETED_ALLOWED id=" + id);
                    }
                }
                return;
            }
            if ("download_remove_fixture".equals(test)) {
                String expected = getIntent().getStringExtra("expected_name");
                if (expected == null || !expected.matches("(Allowed|Other)-[a-f0-9]{12}\\.bin")) throw new IllegalStateException("unexpected completed download fixture");
                long id = getIntent().getLongExtra("download_id", -1);
                DownloadManager manager = (DownloadManager) getSystemService(DOWNLOAD_SERVICE);
                try (android.database.Cursor cursor = manager.query(new DownloadManager.Query().setFilterById(id))) {
                    if (cursor == null || cursor.getCount() != 1 || !cursor.moveToFirst() ||
                            !expected.equals(cursor.getString(cursor.getColumnIndexOrThrow(DownloadManager.COLUMN_TITLE)))) throw new IllegalStateException("completed download fixture mismatch");
                }
                Log.i("YGProviderProbe", "DOWNLOAD_FIXTURE_REMOVED=" + manager.remove(id));
                return;
            }
            if ("media_open".equals(test) || "download_open".equals(test)) {
                String prefix = "media_open".equals(test) ? "MEDIA" : "DOWNLOAD";
                Uri uri = Uri.parse(getIntent().getStringExtra("uri"));
                String mode = getIntent().getStringExtra("open_mode");
                try (android.os.ParcelFileDescriptor ignored =
                             getContentResolver().openFileDescriptor(uri, mode == null ? "r" : mode)) {
                    Log.i("YGProviderProbe", prefix + "_OPEN_ALLOWED uri=" + uri);
                } catch (SecurityException error) {
                    Log.i("YGProviderProbe", prefix + "_OPEN_BLOCKED uri=" + uri + " reason=" + error.getMessage());
                }
                return;
            }
            if ("download".equals(test)) {
                String name = "yg-provider-" + System.nanoTime() + ".bin";
                String url = getIntent().getStringExtra("download_url");
                DownloadManager.Request request =
                        new DownloadManager.Request(Uri.parse(
                                url == null ? "https://example.com/" : url));
                request.setTitle("Storage Isolation provider test");
                request.setRequiresDeviceIdle(getIntent().getBooleanExtra("download_idle", false));
                String destination = getIntent().getStringExtra("download_uri");
                if (destination != null) {
                    request.setDestinationUri(Uri.parse(destination));
                } else {
                    String directory = getIntent().getStringExtra("download_dir");
                    int slash = directory.indexOf('/');
                    request.setDestinationInExternalPublicDir(
                            slash < 0 ? directory : directory.substring(0, slash),
                            slash < 0 ? name : directory.substring(slash + 1) + "/" + name);
                }
                long id = ((DownloadManager) getSystemService(DOWNLOAD_SERVICE)).enqueue(request);
                Log.i("YGProviderProbe", "DOWNLOAD_ALLOWED id=" + id + " name=" + name);
                return;
            }
            throw new IllegalArgumentException("unknown provider test: " + test);
        } catch (SecurityException error) {
            Log.i("YGProviderProbe", "PROVIDER_BLOCKED test=" + test
                    + " message=" + error.getMessage());
        } catch (Exception error) {
            Log.e("YGProviderProbe", "PROVIDER_FAIL test=" + test, error);
        }
    }
}
