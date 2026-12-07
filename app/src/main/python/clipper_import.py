import os
import time
import yt_dlp

def download(url, directory, callback):
    limit = 2 * 1024**3
    base = dict(noplaylist=True, quiet=True, socket_timeout=25, retries=2, cachedir=False)
    callback.stage("Resolving video")
    with yt_dlp.YoutubeDL(dict(base, skip_download=True)) as dl:
        meta = dl.extract_info(url, download=False)
    formats = [f for f in meta.get("formats", []) if f.get("url") and not f.get("has_drm")]
    def video(f): return str(f.get("vcodec", "")).startswith("avc1") and f.get("ext") == "mp4"
    def audio(f): return str(f.get("acodec", "")).startswith("mp4a")
    def rank(f): return (min(f.get("height") or 0, 720), -(max(0,(f.get("height") or 0)-720)), f.get("tbr") or 0)
    combined = sorted([f for f in formats if video(f) and audio(f)], key=rank, reverse=True)
    videos = sorted([f for f in formats if video(f) and f.get("acodec") == "none"], key=rank, reverse=True)
    audios = sorted([f for f in formats if audio(f) and f.get("vcodec") == "none" and f.get("ext") == "m4a"], key=lambda f:f.get("abr") or f.get("tbr") or 0, reverse=True)
    plans = [[(f,"video.mp4")] for f in combined[:3]]
    if videos and audios:
        plans += [[(v,"video.mp4"),(audios[0],"audio.m4a")] for v in videos[:3]]
    if not plans:
        summary = ", ".join(str(f.get("format_id"))+":"+str(f.get("ext"))+":"+str(f.get("vcodec"))+"/"+str(f.get("acodec")) for f in formats[:12])
        raise RuntimeError("No compatible H264/AAC streams. Formats: "+(summary or "none returned by YouTube"))
    errors=[]
    for plan in plans:
        if callback.stopped(): raise RuntimeError("Cancelled")
        for name in os.listdir(directory):
            path=os.path.join(directory,name)
            if os.path.isfile(path): os.remove(path)
        try:
            used=0
            for index,(fmt,name) in enumerate(plan):
                last=0.0
                def progress(info):
                    nonlocal last
                    if callback.stopped(): raise RuntimeError("Cancelled")
                    done=info.get("downloaded_bytes") or 0
                    if used+done>limit: raise RuntimeError("Video exceeds 2 GB")
                    total=info.get("total_bytes") or info.get("total_bytes_estimate") or 0
                    now=time.monotonic()
                    if now-last>.25 or info.get("status")=="finished":
                        stage = "Downloading audio" if name == "audio.m4a" else "Downloading video"
                        pct = min(100,int(done*100/total)) if total else -1
                        eta = info.get("eta")
                        callback.transfer(stage,pct,int(done),int(total),float(info.get("speed") or 0),int(eta) if eta is not None else -1)
                        last=now
                path=os.path.join(directory,name)
                opts=dict(base, format=str(fmt["format_id"]), outtmpl=path, progress_hooks=[progress], max_filesize=limit-used, fixup="never", postprocessors=[])
                with yt_dlp.YoutubeDL(opts) as dl: dl.extract_info(url,download=True)
                if not os.path.isfile(path): raise RuntimeError("Stream file missing")
                used+=os.path.getsize(path)
                if used>limit: raise RuntimeError("Video exceeds 2 GB")
            callback.stage("Preparing downloaded streams")
            return os.path.join(directory,"video.mp4")
        except Exception as exc:
            if callback.stopped(): raise RuntimeError("Cancelled") from exc
            errors.append(str(exc))
    raise RuntimeError("All compatible formats failed: "+"; ".join(errors[-2:]))
