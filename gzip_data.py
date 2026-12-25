# Stores the web pages gzipped in the filesystem image; the server sends them compressed.
Import("env")
import gzip
import os
import shutil

src = os.path.join(env.subst("$PROJECT_DIR"), "data")
out = os.path.join(env.subst("$BUILD_DIR"), "data")
shutil.rmtree(out, ignore_errors=True)
for root, _, files in os.walk(src):
    dest = os.path.join(out, os.path.relpath(root, src))
    os.makedirs(dest, exist_ok=True)
    for name in files:
        path = os.path.join(root, name)
        if name.endswith((".html", ".js", ".css", ".svg", ".json")):
            with open(path, "rb") as f, open(os.path.join(dest, name + ".gz"), "wb") as g:
                g.write(gzip.compress(f.read(), 9, mtime=0))
        else:
            shutil.copy2(path, dest)
env.Replace(PROJECT_DATA_DIR=out)
