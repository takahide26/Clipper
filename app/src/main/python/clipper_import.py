import os
import time
import yt_dlp


def download(url, directory, callback):
    last = 0.0
    def progress(info):
        nonlocal last
        if callback.stopped():
            raise RuntimeError("Cancelled")
        done = info.get("downloaded_bytes") or 0
        if done > 2 * 1024**3:
            raise RuntimeError("Video exceeds 2 GB")
        total = info.get("total_bytes") or info.get("total_bytes_estimate") or 0
        now = time.monotonic()
        if now - last > .25 or info.get("status") == "finished":
            callback.update(min(99, int(done * 100 / total)) if total else -1)
            last = now
    options = {
        "format": "best[ext=mp4][vcodec^=avc1][acodec^=mp4a][protocol=https][height<=720]",
        "outtmpl": os.path.join(directory, "video.%(ext)s"),
        "noplaylist": True, "quiet": True, "no_warnings": True,
        "socket_timeout": 20, "retries": 2, "max_filesize": 2 * 1024**3,
        "progress_hooks": [progress], "cachedir": False,
    }
    with yt_dlp.YoutubeDL(options) as downloader:
        downloader.extract_info(url, download=True)
    path = os.path.join(directory, "video.mp4")
    if callback.stopped() or not os.path.isfile(path):
        raise RuntimeError("Cancelled or no compatible combined MP4 stream")
    callback.update(100)
    return path
