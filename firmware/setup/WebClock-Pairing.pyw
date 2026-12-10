"""Graphical entry point for authenticated WebClock USB pairing."""
from http.client import HTTPException
from pathlib import Path
from queue import Empty, Queue
import ssl
from threading import Event, Thread
import tkinter as tk
from tkinter import filedialog, messagebox, simpledialog, ttk
from urllib.error import HTTPError, URLError

from pair import local_pairing


class GroupDialog(simpledialog.Dialog):
    def __init__(self, parent, groups):
        self.groups = groups
        super().__init__(parent, "選擇群組")

    def body(self, master):
        ttk.Label(master, text="桌鐘要加入哪個群組？").pack(pady=(0, 8))
        self.selection = ttk.Combobox(master, values=[group["name"] for group in self.groups], state="readonly", width=32)
        self.selection.current(0)
        self.selection.pack()
        return self.selection

    def apply(self):
        self.result = self.groups[self.selection.current()]


def main():
    root = tk.Tk()
    root.title("WebClock USB 配對工具")
    root.minsize(470, 260)
    view = ttk.Frame(root, padding=20)
    view.grid(sticky="nsew")
    root.columnconfigure(0, weight=1)
    view.columnconfigure(0, weight=1)

    try:
        from serial import Serial
        from serial.tools.list_ports import comports
    except ImportError:
        messagebox.showerror("需要 PySerial", "請在裝有 Python、Tk 與 PySerial 的環境中開啟配對工具。\n"
                             "如已安裝 WebClock 韌體開發環境，可使用該環境的 Python。", parent=root)
        root.destroy()
        return

    profile = None
    pairing = False
    cancelled = Event()
    ui = Queue()
    status = tk.StringVar(value="讀取從可信 Server 主機取得的 pairing.json。")

    def main_thread(action, *args):
        response = Queue(1)
        ui.put((action, args, response))
        success, result = response.get()
        if not success:
            raise result
        return result

    def process_ui():
        try:
            while True:
                action, args, response = ui.get_nowait()
                try:
                    response.put((True, action(*args)))
                except Exception as error:
                    response.put((False, error))
        except Empty:
            root.after(50, process_ui)

    def select_file():
        nonlocal profile
        selected = filedialog.askopenfilename(title="開啟 Server 配對檔", filetypes=[("WebClock JSON", "*.json")], parent=root)
        if selected:
            profile = Path(selected)
            file_name.configure(text=profile.name)
            update_connect()

    def scan_ports():
        entries = [port.device for port in comports() if (port.vid, port.pid) == (0x303a, 0x1001)]
        ports.configure(values=entries)
        ports.set(entries[0] if entries else "")
        update_connect()

    def update_connect():
        connect.configure(state="normal" if profile and ports.get() else "disabled")

    def answer(title, label, password=False):
        value = main_thread(lambda: simpledialog.askstring(title, label, show="*" if password else None, parent=root))
        if value is None or cancelled.is_set():
            raise InterruptedError("已取消配對。")
        return value

    def select_group(groups):
        group = main_thread(lambda: GroupDialog(root, groups).result)
        if group is None or cancelled.is_set():
            raise InterruptedError("已取消配對。")
        return group

    def finish(message):
        nonlocal pairing
        pairing = False
        if message:
            status.set(message)
        pick.configure(state="normal")
        refresh.configure(state="normal")
        code_entry.configure(state="normal")
        cancel.configure(state="disabled")
        ports.configure(state="readonly")
        update_connect()

    def pair_device(device, pairing_profile, code):
        error_text = ""
        try:
            with Serial(port=None, baudrate=115200, timeout=.3, write_timeout=5) as port:
                port.port = device
                port.dtr = port.rts = False
                port.open()
                local_pairing(port, pairing_profile, pairing_code=code, cancelled=cancelled.is_set,
                              prompt=lambda text: answer("WebClock 配對", text),
                              secret=lambda text: answer("WebClock 配對", text, password=True),
                              report=lambda text: main_thread(status.set, text),
                              choose=select_group, on_confirm=lambda: main_thread(cancel.configure, {"state": "disabled"}))
        except HTTPError as error:
            error.close()
            error_text = f"Server 回應 HTTP {error.code}。請確認帳號、權限及配對碼。"
        except (ssl.SSLError, URLError, HTTPException):
            error_text = "無法安全連線到 Server。請核對配對檔及加密連線位址。"
        except (ValueError, OSError, TypeError, KeyError) as error:
            error_text = str(error) if isinstance(error, (ValueError, OSError)) else "Server 未回傳有效配對資料。"
        finally:
            main_thread(finish, error_text)

    def connect_device():
        nonlocal pairing
        if not profile or not ports.get():
            return
        pairing = True
        cancelled.clear()
        code = code_entry.get()
        for control in (pick, refresh, ports, code_entry, connect):
            control.configure(state="disabled")
        cancel.configure(state="normal")
        status.set("正在確認 Server 身分。")
        Thread(target=pair_device, args=(ports.get(), profile, code), daemon=True).start()

    def close():
        if not pairing:
            root.destroy()
        elif str(cancel["state"]) == "normal":
            cancelled.set()
            status.set("正在取消。若桌鐘已確認，請到裝置清單查閱結果。")
        else:
            status.set("配對已送出，正在等待桌鐘回報。")

    ttk.Label(view, text="WebClock USB 配對", font=("TkDefaultFont", 17, "bold")).grid(sticky="w")
    ttk.Label(view, text="將已配網的桌鐘接上 USB，並開啟桌鐘的「USB 配對」。", wraplength=430).grid(sticky="w", pady=(6, 16))
    pick = ttk.Button(view, text="選擇 Server 配對檔", command=select_file)
    pick.grid(sticky="w")
    file_name = ttk.Label(view, wraplength=430)
    file_name.grid(sticky="w", pady=(4, 12))
    ttk.Label(view, text="USB 桌鐘").grid(sticky="w")
    ports = ttk.Combobox(view, state="readonly")
    ports.grid(sticky="ew", pady=(4, 12))
    ports.bind("<<ComboboxSelected>>", lambda _event: update_connect())
    ttk.Label(view, text="配對碼（使用舊版群組配對可留空）").grid(sticky="w")
    code_entry = ttk.Entry(view, show="*")
    code_entry.grid(sticky="ew", pady=(4, 12))
    actions = ttk.Frame(view)
    actions.grid(sticky="w")
    refresh = ttk.Button(actions, text="重新偵測", command=scan_ports)
    refresh.pack(side="left")
    connect = ttk.Button(actions, text="開始配對", command=connect_device, state="disabled")
    connect.pack(side="left", padx=8)
    cancel = ttk.Button(actions, text="取消", command=cancelled.set, state="disabled")
    cancel.pack(side="left")
    ttk.Label(view, textvariable=status, wraplength=430).grid(sticky="w", pady=(16, 0))
    root.protocol("WM_DELETE_WINDOW", close)
    scan_ports()
    root.after(50, process_ui)
    root.mainloop()


if __name__ == "__main__":
    main()
