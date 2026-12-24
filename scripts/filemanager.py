#!/usr/bin/env python3
"""PEPit file manager.

Transport: serial port by default, or the TCP dev server with --tcp <host>[:port]
(or the PEPIT_TCP environment variable).

Interactive mode (no arguments):
  filemanager.py

Non-interactive CLI mode:
  filemanager.py cat <devicePath>
  filemanager.py dl  <devicePath> <localPath>
  filemanager.py ul  <localPath> <devicePath>
  filemanager.py hard-reset
  filemanager.py monitor <seconds> [substring]
"""
import time
import re
import os.path
import os
import sys
import readline
import atexit
import binascii
import struct
import socket
import select

try:
    import serial
    import serial.serialutil
    from esptool.cmds import detect_chip
except ImportError:
    serial = None
    detect_chip = None

MAX_RETRIES = 5
MAX_READ_RETRIES = 1
PORT_NAME = "/dev/ttyACM"
BAUD_RATE = 115200
TCP_PORT = 8255
detectedPortName = None

FILE_BUFFER_BLOCK_SIZE = 4096

histfile = os.path.join(os.path.expanduser("~"), ".pepit_fm_history")
try:
    readline.read_history_file(histfile)
    # default history len is -1 (infinite), which may grow unruly
    readline.set_history_length(1000)
except FileNotFoundError:
    pass

atexit.register(readline.write_history_file, histfile)

def connectSerial():
    global detectedPortName
    ser = None
    for i in range(10):
        try:
            ser = serial.Serial(f"{PORT_NAME}{i}", 115200, timeout=2)
            detectedPortName = f"{PORT_NAME}{i}"
            print(f"Port {PORT_NAME}{i} connected")
            break
        except serial.serialutil.SerialException:
            print(f"Port {PORT_NAME}{i} not found")
    return ser

class SocketTransport:
    # Same call surface as pyserial for the methods this script uses
    def __init__(self, host, port, timeout=2):
        self.sock = socket.create_connection((host, int(port)), timeout)
        self.timeout = timeout
        self.name = f"{host}:{port}"
        self.rx = b""

    def _fill(self, wait):
        end = time.time() + wait
        while True:
            if not select.select([self.sock], [], [], max(0.0, end-time.time()))[0]:
                return
            try:
                chunk = self.sock.recv(4096)
            except (OSError, socket.timeout):
                return
            if not chunk:
                return
            self.rx += chunk
            return

    @property
    def in_waiting(self):
        if not self.rx:
            self._fill(0)
        return len(self.rx)

    def write(self, data):
        if isinstance(data,str):
            data = data.encode("utf-8")
        self.sock.sendall(data)
        return len(data)

    def read(self, size=1):
        if not self.rx:
            self._fill(self.timeout)
        out, self.rx = self.rx[:size], self.rx[size:]
        return out

    def read_until(self, expected, timeout=None):
        if isinstance(expected,str):
            expected = expected.encode("utf-8")
        wait = self.timeout if timeout is None else timeout
        end = time.time() + wait
        while expected not in self.rx:
            remaining = end - time.time()
            if remaining <= 0:
                break
            self._fill(remaining)
        if expected in self.rx:
            split = self.rx.find(expected) + len(expected)
            out, self.rx = self.rx[:split], self.rx[split:]
            return out
        out, self.rx = self.rx, b""
        return out

    def readline(self):
        return self.read_until(b"\n")

    def flush(self):
        self.sock.sendall(b"")

    def reset_input_buffer(self):
        self.rx = b""

    def reset_output_buffer(self):
        pass

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

def connectTcp(spec):
    host, _, port = spec.partition(":")
    port = int(port or TCP_PORT)
    try:
        sock = SocketTransport(host, port)
    except OSError as e:
        print(f"Could not connect to {host}:{port}: {e}")
        return None
    print(f"Connected to {host}:{port}")
    return sock

def connectTransport():
    spec = None
    for i, arg in enumerate(sys.argv):
        if arg in ("--tcp", "-t"):
            nxt = sys.argv[i+1] if i+1 < len(sys.argv) else None
            if nxt and not nxt.startswith("-") and nxt not in ("cat", "dl", "ul", "hard-reset", "monitor"):
                spec = nxt
                del sys.argv[i:i+2]
            else:
                spec = os.environ.get("PEPIT_TCP")
                del sys.argv[i:i+1]
            break
    spec = spec or os.environ.get("PEPIT_TCP")
    if spec:
        return connectTcp(spec)
    if serial is None:
        print("pyserial is not installed. Use --tcp <host>[:port] or set PEPIT_TCP")
        return None
    return connectSerial()

ser = connectTransport()

def reset():
    global ser
    if ser is None:
        print("Nothing to reset")
        return
    if isinstance(ser, SocketTransport):
        print("Hard reset is not available over TCP. Use the 'reset ' command (deep sleep reset), which drops this connection.")
        return
    print("Resetting...")
    ser.close()
    with detect_chip(detectedPortName, connect_mode="usb_reset") as esp:
        esp.hard_reset()
    time.sleep(3)
    ser = connectSerial()

def writeFileBlocked(path, data):
    print("Starting writeFileBlocked()")
    st = time.time()
    if isinstance(path,str):
        path = path.encode("utf-8")
    if isinstance(data,str):
        data = data.encode("utf-8")
    ser.flush()
    print(" ")
    print(" ulb "+path.decode("utf-8"))
    print(len(data))
    ser.write(b" ulb "+path+b"\n")
    ser.write(str(len(data)).encode("utf-8")+b"\n")
    print("Waiting for 'Starting transmission'")
    while b"Starting transmission" not in (l := ser.readline().strip()):
        print(l)
        if b"REQUEST_RESEND_CRC_CHECK" in l:
            break
    print("Found 'Starting transmission'")

    blockCount = 1+len(data)
    fileStartTime = time.time()
    blockId = 0
    for i in range(0, 1+len(data), FILE_BUFFER_BLOCK_SIZE):
        cycleStart = time.time()
        chunk = data[i:i+FILE_BUFFER_BLOCK_SIZE]
        crc32 = binascii.crc32(chunk)
        while True:
            ser.write(struct.pack("<II", blockId, crc32))
            ser.write(chunk)
            ser.flush()

            r = ser.read_until(b"_CRC_CHECK")
            if b"SUCCESSFUL_CRC_CHECK" in r:
                cycleTime = time.time()-cycleStart
                kbs = (FILE_BUFFER_BLOCK_SIZE/1024)/cycleTime
                if (i//10000 % 10 == 0):
                    print(f"Block {i}/{blockCount}, {kbs} kB/s")
                sys.stdout.flush()
                blockId += 1
                break
            elif b"REQUEST_RESEND_CRC_CHECK" in r:
                print("Resending block")
                sys.stdout.flush()
            elif b"Done writing tmp file" in r:
                print("Finished after drop")
                break
            else:
                print("Did not receive ACK/NACK")
                print(r)
                sys.stdout.flush()

    print()
    ser.write(b" "*20)
    fileTime = time.time() - fileStartTime
    kbs = (len(data)/1024.0)/fileTime
    ser.read_until(b"Renamed tmp file to final file")
    print(f"Done uploading, took {fileTime}s, average speed: {kbs} kB/s")
    print(time.time()-st)
    print("Finished writeFileBlocked()")

def readFile(path, retry=0):
    if retry>=MAX_RETRIES:
        print(f"Giving up downloading {path}")
        raise RuntimeError(f"Giving up downloading {path}")
    if isinstance(path,str):
        path = path.encode("utf-8")
    ser.flush()
    ser.reset_input_buffer()
    ser.reset_output_buffer()
    ser.write(b" catl "+path+b"\n")
    res = b""
    readRetry = 0
    while not res.endswith(b"Read from file: \r\n"):
        read = ser.read(1)
        if len(read) <= 0:
            readRetry += 1
            print("Nothing here, retrying")
        else:
            readRetry = 0
        if readRetry > MAX_READ_RETRIES:
            print(f"Failed to download {path} due to nothing to read. Retrying.")
            return readFile(path, retry + 1)
        res += read
    lines = res.strip().splitlines()
    try:
        fileLen = int(lines[-2])
    except:
        print(f"Failed to download {path} due to wrong fileLen. Retrying.")
        reset()
        time.sleep(20)
        return readFile(path, retry + 1)
    print(f"File len: {fileLen}")
    out = ser.read(fileLen)
    readRetry = 0
    for i in range(3):
        if len(out)<fileLen:
            read = ser.read(fileLen - len(out))
            out += read
            if len(read) <= 0:
                readRetry += 1
                print("Nothing here, retrying")
            else:
                readRetry = 0
            if readRetry > MAX_READ_RETRIES:
                print(f"Failed to download {path} due to nothing to read. Retrying.")
                reset()
                return readFile(path, retry + 1)
    print(f"Bytes read: {len(out)}")
    if len(out) != fileLen:
        print(f"Failed to download {path}, retrying.")
        reset()
        return readFile(path, retry + 1)
    return out

def ls(path, absolute=False):
    if isinstance(path,str):
        path = path.encode("utf-8")
    if len(path)>1 and path[-1:]==b"/":
        path = path[:-1]
    ser.flush()
    ser.reset_input_buffer()
    ser.reset_output_buffer()
    ser.write(b" ls "+path+b"\n")
    res = b""
    while not res.endswith(b"\r\n$ "):
        res += ser.read(1)
    prefix = path if absolute else b""
    dirs  = [ os.path.join(prefix, x.strip()[6:]) for x in res.splitlines() if x.strip().startswith(b"DIR : ") ]
    files = [ tuple(x.strip()[6:].split(b" SIZE: ")) for x in res.splitlines() if x.strip().startswith(b"FILE: ") ]
    files = [ (os.path.join(prefix, x[0]), int(x[1])) for x in files ]
    return {"dirs":dirs, "files":files}

def leftPad(s, lm):
    l = lm - len(s)
    if (l<=0):
        return s
    return " "*l + s

def rightPad(s, lm):
    l = lm - len(s)
    if (l<=0):
        return s
    return s + " "*l

def lsl(path):
    entries = list(os.scandir(path))
    print("\n#### ON PC")
    printLs({
        "dirs": [ x.name.encode("utf-8") for x in entries if x.is_dir() ],
        "files": [ (x.name.encode("utf-8"), x.stat().st_size) for x in entries if x.is_file() ],
    })

def printLs(lsData):
    print("DIRs:")
    print("\n".join([ "          "+x.decode("utf-8") for x in lsData["dirs"]]))

    print("Files:")
    print("\n".join([ leftPad(str(x[1]),8)+"  "+x[0].decode("utf-8") for x in lsData["files"]]))

def ul(src, target):
    ulb(src, target)

def ulb(src, target):
    with open(src.strip(), "rb") as f:
        data = f.read()
    writeFileBlocked(target.strip(), data)

def dl(src, target):
    data = readFile(src.strip())
    with open(target.strip(), "wb") as f:
        f.write(data)

def issueCommand(command, param):
    if isinstance(command,str):
        command = command.encode("utf-8")
    if isinstance(param,str):
        param = param.encode("utf-8")
    ser.flush()
    ser.reset_input_buffer()
    ser.reset_output_buffer()
    ser.write(b" "+command+b" "+param+b"\n")
    res = b""
    time.sleep(0.5)
    while ser.in_waiting > 0:
        res += ser.read(ser.in_waiting)
        time.sleep(0.5)
    return res

def mkdir(path):
    res = issueCommand("mkdir", path)
    if res:
        print(res.decode("utf-8"))

def rmdir(path):
    res = issueCommand("rmdir", path)
    if res:
        print(res.decode("utf-8"))

def rm(path):
    res = issueCommand("rm", path)
    if res:
        print(res.decode("utf-8"))

def rmdirr(path):
    lsres = ls(path)
    if isinstance(path, str):
        path = path.encode("utf-8")
    for file in lsres["files"]:
        rm(os.path.join(path, file[0]))
    for dir in lsres["dirs"]:
        rmdirr(os.path.join(path, dir))
        rmdir(os.path.join(path, dir))
    rmdir(path)

def ulm(paths):
    ulbm(paths)

def ulbm(paths):
    st = time.time()
    for path in paths:
        ulb(path[1:], path)
    print("Done uploading multiple")
    print(time.time()-st)

def ulr(src, target):
    ulbr(src, target)

def ulbr(src, target):
    st = time.time()
    print(f"ULBR {src} {target}")
    paths = os.listdir(src)
    mkdir(target)
    for path in paths:
        srcPath = os.path.join(src, path)
        targetPath = os.path.join(target, path)
        if os.path.isdir(srcPath):
            ulbr(srcPath, targetPath)
        elif os.path.isfile(srcPath):
            print(f"ULB {srcPath} {targetPath}")
            ulb(srcPath, targetPath)
    print("Done uploading recursively")
    print(time.time()-st)

def dlr(src, target):
    start = time.time()
    os.makedirs(target, exist_ok=True)
    print(f"DLR {src} {target}")
    lsres = ls(src)
    for file in lsres["files"]:
        filePath = file[0].decode("utf-8")
        print(f"DL {os.path.join(src, filePath)} {os.path.join(target, filePath)}")
        dl(os.path.join(src, filePath), os.path.join(target, filePath))
    for dir in lsres["dirs"]:
        dirPath = dir.decode("utf-8")
        dlr(os.path.join(src, dirPath), os.path.join(target, dirPath))
    print(f"Took {time.time()-start}s")

def monitor():
    while True:
        line = ser.readline()
        if len(line.strip())>0:
            line = line.strip(b"\r\n")
            print(repr(line)[2:-1])

def monitor_n(seconds, substring=None):
    ser.reset_input_buffer()
    end = time.time() + seconds
    while time.time() < end:
        line = ser.readline()
        if len(line) == 0:
            continue
        line = line.strip(b"\r\n")
        if len(line) == 0:
            continue
        text = line.decode("utf-8", "ignore")
        if substring is None or substring in text:
            print(text)

def checkDoublePath(param):
    path = param.split(" ")
    if len(path) == 1:
        return [
            path[0][1:],
            path[0]
        ]
    else:
        return [
            path[0][1:],
            path[1]
        ]

def checkDoublePathDl(param):
    path = param.split(" ")
    if len(path) == 1:
        return [
            path[0],
            path[0][1:]
        ]
    else:
        return [
            path[0],
            path[1][1:]
        ]

def printHelp():
    print("ls [path]                   Lists directory content on PEPit. Path is optional")
    print("lsa [path]                  Like ls, but lists paths with absolute names")
    print("lsl [path]                  Like ls but lists directory content on the local PC instead")
    print("cd [path]                   Changes the current working directory. Path is mandatory")
    print("mkdir [path]                Creates a new directory on PEPit. Path is mandatory")
    print("rmdir [path]                Deletes the given empty directory from PEPit")
    print("rmdirr [path]               Deletes the given directory and all files and directories in it from PEPit")
    print("rm [path]                   Deletes the given file from PEPit")
    print("cat [path]                  Reads the given file from PEPit and displays it in command line")
    print("ul [srcpath] [targetpath]   Uploads the given file to PEPit. Targetpath is optional")
    print("ulm [path1] [path2] [...]   Uploads the given files to PEPit.")
    print("ulr [srcpath] [targetpath]  Uploads the given directory and all files in it to PEPit. Targetpath is optional")
    print("uls [srcpath] [targetpath]  Alias for ul. Kept for compatibility with PEPit versions <9.0.")
    print("ulsm [path1] [path2] [...]  Alias for ulm.")
    print("ulsr [srcpath] [targetpath] Alias for ulr.")
    print("dl [srcpath] [targetpath]   Downloads the given file from PEPit. Targetpath is optional")
    print("dlr [srcpath] [targetpath]  Downloads the given directory and all files in it from PEPit. Targetpath is optional")
    print("clearprefs                  Permanently deletes the prefs on PEPit.")
    print("backupprefs                 Backs up prefs to /prefsBackup.bin on SD card.")
    print("restoreprefs                Restores prefs backup from /prefsBackup.bin on SD card.")
    print("printprefs                  Prints the content of the prefs to the terminal.")
    print("startgame <profile> <game>  Programmatic menu selection: arms the profile and game pages")
    print("                            to pick the first entry matching these names (case-insensitive,")
    print("                            or a 0-based slot index), skipping the game description screen.")
    print("                            Quote the profile if its name has a space (the game is the rest")
    print("                            of the line); '-' or an omitted half leaves that page interactive.")
    print("delay                       Pauses the execution for a given amount of seconds.")
    print("monitor [seconds] [substring] Shows serial output passively. With seconds, stops after that many seconds; optional substring filters lines.")
    print("reset                       Reboots the PEPit and reconnects after boot")
    print("exit                        Exits the file manager")
    print("--tcp <host>[:port]         Use the dev server on the PEPit (port 8255) instead of a serial port")

def parseInput(inp, localRoot, pwd):
    inp = re.sub(" +", " ",inp).strip()
    cmd = inp.split(" ")[0]
    param = inp[len(cmd):].strip()
    param = " ".join([ os.path.join(pwd, x) for x in param.split(" ") ])
    if cmd == "delay":
        time.sleep(float(param[1:])/1000)
    elif cmd == "lsa":
        print("\n#### ON PEPit")
        printLs(ls(param if param else pwd, True))
    elif cmd == "ls":
        print("\n#### ON PEPit")
        printLs(ls(param if param else pwd, False))
    elif cmd == "lsl":
        if (param):
            lsl(os.path.join(localRoot, param[1:]))
        else:
            lsl(os.path.join(localRoot, pwd[1:]))
    elif cmd == "mkdir":
        mkdir(param)
    elif cmd == "rmdir":
        rmdir(param)
    elif cmd == "rmdirr":
        rmdirr(param)
    elif cmd == "rm":
        rm(param)
    elif cmd == "cat":
        print("cat: '"+param+"'")
        res = readFile(param)
        res = res.decode("utf-8")
        print("File content:")
        print(res)
    elif cmd in ("uls", "ul"):
        path = checkDoublePath(param)
        ul(path[0], path[1])
    elif cmd in ("ulsm", "ulm"):
        paths  = param.split(" ")
        ulm(paths)
    elif cmd in ("ulsr", "ulr"):
        path = checkDoublePath(param)
        print(path)
        ulr(path[0], path[1])
    elif cmd == "dl":
        path = checkDoublePathDl(param)
        dl(path[0], path[1])
    elif cmd == "dlr":
        path = checkDoublePathDl(param)
        print(path)
        dlr(path[0], path[1])
    elif cmd == "cd":
        if (param.startswith("/")):
            newPwd = os.path.abspath(param)
        else:
            newPwd = os.path.abspath(os.path.join(pwd, param))
        if os.path.isdir(os.path.join(localRoot, newPwd[1:])):
            pwd = newPwd
            print(pwd)
        else:
            print(f"Path not found: {newPwd}")
    elif cmd == "printprefs":
        res = issueCommand("dumpnamespaces", b"")
        if res:
            print(res.decode("utf-8", "ignore"))
    elif cmd == "startgame":
        # Names, not paths: the line must reach the device untouched (a game name can hold spaces)
        res = issueCommand("startgame", inp[len(cmd):].strip())
        if res:
            print(res.decode("utf-8", "ignore"))
    elif cmd == "clearprefs":
        res = issueCommand("clearprefs", b"")
        if res:
            print(res.decode("utf-8", "ignore"))
    elif inp == "backupprefs":
        res = issueCommand("backupprefs", b"")
        if res:
            print(res.decode("utf-8", "ignore"))
    elif inp == "restoreprefs":
        res = issueCommand("restoreprefs", b"")
        if res:
            print(res.decode("utf-8", "ignore"))
    elif cmd == "monitor":
        raw = inp[len(cmd):].strip()
        if raw:
            parts = raw.split(" ")
            monitor_n(float(parts[0]), parts[1] if len(parts) > 1 else None)
        else:
            monitor()
    elif inp == "exit":
        exit()
    elif inp == "reset":
        res = issueCommand("reset", b"")
        if res:
            print(res.decode("utf-8", "ignore"))
    elif inp == "hard-reset":
        reset()
    else:
        print(f"Unknown command: {inp}")
        printHelp()
    return pwd

def cliMain():
    cmd = sys.argv[1]
    if ser is None and cmd != "hard-reset":
        print("No transport. Use --tcp <host>[:port] (or PEPIT_TCP) for the dev server, otherwise a serial port is required.")
        return
    if cmd == "cat":
        print(readFile(sys.argv[2]).decode("utf-8", "ignore"))
    elif cmd == "dl":
        data = readFile(sys.argv[2])
        with open(sys.argv[3], "wb") as f:
            f.write(data)
        print(f"Saved {sys.argv[2]} -> {sys.argv[3]} ({len(data)} bytes)")
    elif cmd == "ul":
        with open(sys.argv[2], "rb") as f:
            data = f.read()
        writeFileBlocked(sys.argv[3], data)
    elif cmd == "hard-reset":
        reset()
    elif cmd == "monitor":
        secs = float(sys.argv[2])
        sub = sys.argv[3] if len(sys.argv) > 3 else None
        monitor_n(secs, sub)
    else:
        print(f"Unknown command: {cmd}")
        print(__doc__)

def main():
    if len(sys.argv) >= 2:
        cliMain()
        return
    if ser is None:
        print("No transport. Use --tcp <host>[:port] (or PEPIT_TCP) for the dev server, otherwise a serial port is required.")
        exit(1)
    if ("WIPSDCardContent" in os.getcwd()):
        localRoot = os.path.abspath(os.path.join(os.path.join(os.path.join(__file__, os.pardir), os.pardir), "WIPSDCardContent"))
    else:
        localRoot = os.path.abspath(os.path.join(os.path.join(os.path.join(__file__, os.pardir), os.pardir), "SDCardContent"))
    os.chdir(localRoot)
    print(f"Using root folder {localRoot}")
    pwd = "/"
    while True:
        inp = input(f"{pwd} $ ")
        for segment in inp.split(";"):
            pwd = parseInput(segment, localRoot, pwd)


if __name__ == "__main__":
    main()
