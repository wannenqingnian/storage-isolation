"""Execute the native-generated directory predicate against SQLite fixtures."""
import sqlite3
import subprocess
import sys

result = subprocess.run(
    [sys.argv[1], "shell", "/data/local/tmp/zygisk_tests"],
    check=True, capture_output=True, encoding="utf-8",
)
selection = next(line.removeprefix("MEDIA_SELECTION_TEST=")
                 for line in result.stdout.splitlines() if line.startswith("MEDIA_SELECTION_TEST="))
paths = [
    "Pictures/O'Brien%_/", "Pictures/O'Brien%_/nested/", "Download/相册/",
    "Download/相册/nested/", "Pictures/O'BrienXY/", "Pictures/O'Brien%_Sibling/",
    "Pictures/other/", "Download/相册Sibling/", "Download/", None,
]
database = sqlite3.connect(":memory:")
database.execute("CREATE TABLE media (relative_path TEXT, marker INTEGER)")
database.executemany("INSERT INTO media VALUES (?, ?)", [(path, i) for i, path in enumerate(paths)])
actual = [row[0] for row in database.execute("SELECT relative_path FROM media WHERE " + selection + " ORDER BY marker")]
if actual != paths[:4]:
    raise AssertionError((actual, paths[:4]))
actual = [row[0] for row in database.execute(
    "SELECT marker FROM media WHERE (" + selection + ") AND (marker >= ?) ORDER BY marker", (2,))]
if actual != [2, 3]:
    raise AssertionError(actual)
print(result.stdout, end="")
downloads = next(line.removeprefix("DOWNLOAD_SELECTION_TEST=")
                 for line in result.stdout.splitlines() if line.startswith("DOWNLOAD_SELECTION_TEST="))
database.execute("CREATE TABLE downloads (_data TEXT, hint TEXT, marker INTEGER)")
root = "/storage/emulated/0/Download/Private/"
uri = "file://" + root
rows = [(root + "done.bin", None), (None, uri + "pending.bin"),
        (None, uri + "a%23%25.bin"), (None, uri + "%2e%2e/Outside/a"),
        (None, uri + "../Outside/a"), (None, uri + "a%2F..%2Foutside"),
        (None, uri + "a%00.bin"), (None, uri + "a?query"),
        (root + "../Other/file", uri + "pending.bin"),
        ("/storage/emulated/0/Download/Other/file", uri + "pending.bin"),
        (None, "file:///storage/emulated/10/Download/Private/file"), (None, None)]
database.executemany("INSERT INTO downloads VALUES (?, ?, ?)", [(path, hint, i) for i, (path, hint) in enumerate(rows)])
actual = [row[0] for row in database.execute("SELECT marker FROM downloads WHERE " + downloads + " ORDER BY marker")]
if actual != [0, 1, 2]:
    raise AssertionError(actual)
print("SQLite pending download filtering: allowed targets, escapes, NULL, wrong user and actual path priority passed")
print("SQLite directory filtering: exact folder, descendant, quote, wildcard, Unicode, NULL and existing condition passed")
