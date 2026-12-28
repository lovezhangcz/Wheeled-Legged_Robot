"""通过 BLE 让主板或摄像头 BOOT 试连并记住 Wi-Fi。"""
import argparse
import asyncio
import queue
import threading
import tkinter as tk
from tkinter import ttk

if __package__:
    from . import ble_loop
else:
    import ble_loop


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--address", help="指定 BLE 地址")
    parser.add_argument("--board", choices=ble_loop.NAMES, default="robot")
    parser.add_argument("--name")
    args = parser.parse_args()
    args.name = args.name or ble_loop.NAMES[args.board]
    args.password = ble_loop.DEFAULT_PASS
    device = "ESP32-CAM 摄像头" if args.board == "camera" else "轮足机器人"
    root = tk.Tk()
    root.title(device + " · BLE 配网")
    root.resizable(False, False)
    panel = ttk.Frame(root, padding=22)
    panel.pack()
    ttk.Label(panel, text="连接 2.4 GHz Wi-Fi", font=("Microsoft YaHei UI", 15, "bold")).pack(anchor="w")
    ttk.Label(panel, text=f"{args.name}   {args.address or ''}   ·   DHCP 自动获取地址").pack(anchor="w", pady=(4, 16))
    ttk.Label(panel, text="网络名称（SSID）").pack(anchor="w")
    ssid = ttk.Entry(panel, width=48)
    ssid.pack(fill="x", pady=(3, 10))
    ttk.Label(panel, text="Wi-Fi 密码（开放网络可留空）").pack(anchor="w")
    secret = ttk.Entry(panel, show="●")
    secret.pack(fill="x", pady=(3, 10))
    notice = "配网会进入摄像头 BOOT，暂停预览。" if args.board == "camera" else "请先平放或固定机器人。配网会进入 BOOT，停止运动控制。"
    ttk.Label(panel, text=notice + "\nBLE 配网未加密，请在可信环境使用。电脑不会保存密码。").pack(anchor="w")
    status = tk.StringVar(value="连接成功后，设备会记住这个网络。")
    ttk.Label(panel, textvariable=status, wraplength=410, foreground="#165a8d").pack(anchor="w", pady=12)
    results = queue.Queue()

    def worker(name, password):
        try:
            net = asyncio.run(ble_loop.provision(args, name, password))
        except (RuntimeError, ValueError, TimeoutError) as exc:
            results.put((None, str(exc) or "连接超时，请重试"))
        except Exception:
            results.put((None, "通信中断，请确认蓝牙已开启且没有其他程序占用设备。"))
        else:
            results.put((net["ip"], None))

    def check():
        try:
            ip, error = results.get_nowait()
        except queue.Empty:
            root.after(150, check)
            return
        if error:
            status.set(error)
            for widget in (button, ssid, secret):
                widget.configure(state="normal")
            secret.focus_set()
        else:
            status.set(f"已连接并保存。设备地址为 {ble_loop.endpoint(ip, args.board)}，窗口将在 8 秒后关闭。")
            print("Wi-Fi saved", ip, flush=True)
            root.after(8000, root.destroy)

    def submit(event=None):
        if button.instate(["disabled"]):
            return
        values = ssid.get(), secret.get()
        secret.delete(0, tk.END)
        for widget in (button, ssid, secret):
            widget.configure(state="disabled")
        status.set("正在通过蓝牙配网并等待设备获取 IP，请稍候…")
        threading.Thread(target=worker, args=values, daemon=True).start()
        root.after(150, check)

    button = ttk.Button(panel, text="连接并保存", command=submit)
    button.pack(fill="x", ipady=5)
    root.bind("<Return>", submit)
    root.attributes("-topmost", True)
    root.after(1500, lambda: root.attributes("-topmost", False))
    ssid.focus_set()
    root.mainloop()


if __name__ == "__main__":
    main()
