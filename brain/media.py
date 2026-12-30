"""Streaming and audio helpers used by the desktop client."""
import array
import math
import threading
import time
from urllib.error import HTTPError

from tools.robot_loop import api, DEFAULT_USER, DEFAULT_PASS
from .devices import media_path, open_media, pcm_parts, speech


def frames(source):
    """Read the camera firmware's multipart MJPEG without re-encoding."""
    while True:
        line = source.readline(128)
        if not line:
            raise OSError("视频流已断开")
        if not line.strip():
            continue
        if line.strip() != b"--wheelcam":
            raise ValueError("视频流格式异常")
        size = 0
        for _ in range(8):
            line = source.readline(256)
            if line == b"\r\n":
                break
            name, _, value = line.partition(b":")
            if name.lower() == b"content-length":
                size = int(value)
        if line != b"\r\n" or not 0 < size <= 512000:
            raise ValueError("无效的 JPEG 帧头")
        data = source.read(size)
        if len(data) != size:
            raise OSError("视频帧不完整")
        yield data


def video(addr, settings, cancel, publish):
    width, continuous, quality = settings
    dest = media_path("/stream.mjpg" if continuous else "/capture.jpg",
                      {"width": [width], "quality": [quality]})
    start, count, total, stats = time.monotonic(), 0, 0, ""
    while not cancel.is_set():
        try:
            with open_media(addr, dest) as response:
                for data in frames(response) if continuous else [response.read(512001)]:
                    if cancel.is_set():
                        return
                    if not data.startswith(b"\xff\xd8") or len(data) > 512000:
                        raise ValueError("图像数据无效")
                    count += 1
                    total += len(data)
                    elapsed = time.monotonic() - start
                    if elapsed >= 1:
                        stats = f"{count/elapsed:.1f} fps   ·   {total/elapsed/1000:.0f} kB/s"
                        start, count, total = time.monotonic(), 0, 0
                    publish(data, stats)
        except HTTPError as exc:
            exc.close()
            raise RuntimeError({409: "视频通道被占用", 401: "摄像头认证失败"}.get(exc.code, str(exc))) from exc


def monitor(addr, side, cancel, level):
    import miniaudio as ma

    # Keep a bounded buffer. Network stalls produce silence, never stale playback.
    pending = bytearray()
    lock = threading.Lock()

    def feed():
        n = yield b""
        while True:
            size = n * 2
            with lock:
                data = bytes(pending[:size])
                del pending[:len(data)]
            n = yield data.ljust(size, b"\0")

    output = feed()
    next(output)
    try:
        with open_media(addr, media_path("/audio.pcm", {"slot": [side]})) as response:
            with ma.PlaybackDevice(nchannels=1, sample_rate=8000, buffersize_msec=100) as device:
                tail = b""
                started = False
                while not cancel.is_set():
                    data = tail + response.read1(2048)
                    if cancel.is_set():
                        return
                    if len(data) == len(tail):
                        raise OSError("监听已断开")
                    tail = data[len(data)//2*2:]
                    block = data[:len(data)-len(tail)]
                    with lock:
                        pending.extend(block)
                        if len(pending) > 8000:
                            del pending[:-2400]
                    if not started and len(pending) >= 1600:
                        device.start(output)
                        started = True
                    peak = max(map(abs, array.array("h", block)), default=0)
                    level(round(100 * math.sqrt(peak / 32768)))
    except HTTPError as exc:
        exc.close()
        raise RuntimeError("麦克风被占用" if exc.code == 409 else str(exc)) from exc


def render(kind, value, volume):
    if kind == "speech":
        samples = array.array("h", speech(value))
        gain = 28000 / max(1, max(map(abs, samples), default=0))
    elif kind == "tone":
        samples = (4000 * math.sin(i*math.pi/10) * min(1, i/160, (4799-i)/160) for i in range(4800))
        gain = 1
    else:
        import miniaudio as ma
        stream = ma.stream_file(value, nchannels=1, sample_rate=16000, frames_to_read=80000)
        try:
            samples = next(stream, None)
            if not samples:
                raise ValueError("无法解码音频")
        finally:
            stream.close()
        gain = 1
    gain *= volume / 100
    return array.array("h", (round(x*gain) for x in samples)).tobytes()


def play(addr, kind, value, volume, cancel, progress):
    parts = list(pcm_parts(render(kind, value, volume)))
    for i, block in enumerate(parts, 1):
        if cancel.is_set():
            return
        progress(f"播放中  {i} / {len(parts)}")
        api(addr, DEFAULT_USER, DEFAULT_PASS, "/api/audio/play", method="POST", raw=block, timeout=15)
        if cancel.wait(len(block)/32000 + .15):
            return


def stop(addr):
    api(addr, DEFAULT_USER, DEFAULT_PASS, "/api/audio/stop", method="POST", raw=b"", timeout=4)
