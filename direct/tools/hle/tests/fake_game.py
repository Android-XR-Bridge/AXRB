"""Stands in for axrb-direct.exe in the tests: writes measurement windows to
AXRB_DIRECT_LOG as FAKE_MODE says (ok, exit, crash, hang, none, throwing,
noisy)."""
import os
import sys
import time

mode = os.environ.get("FAKE_MODE", "ok")
main = os.environ.get("FAKE_MAIN", "UnityMain")
count = 0


def window(log):
    global count
    count += 1
    log.write(f"{count * 5.0:9.3f}  1234 I/xr: 200.0 fps (1000 frames in 5.0 s); CPU ms/frame: process 10.00, guest threads 9.90; "
              f"{main} 3.50 (986 calls), UnityGfxDeviceW 1.10 (970 calls), Job.Worker 1 1.00 (500 calls)\n")
    log.flush()


with open(os.environ["AXRB_DIRECT_LOG"], "w") as log:
    log.write("    0.100  1234 I/loader: started " + " ".join(sys.argv[1:3]) + "\n")
    log.flush()
    if mode == "none":
        time.sleep(600)
    if mode == "noisy":  # what a healthy game logs
        log.write("    0.148  1234 W/loader: libUnreal.so: 146 import(s) not provided (glGetError, ...)\n"
                  "E/Unity(4243): [OculusAchievementProvider] Oculus.Platform.Models.Error\n\n"
                  "W/Unity(4243): The referenced script on this Behaviour is missing!\n"
                  "E/Unity(4243): FormatException: Invalid format\n  at Game.Clip.Load (System.String json) [0x00000] in <0>:0 \n\n")
    for _ in range(6):
        window(log)
        if mode == "throwing":  # every frame, from two places; frames go on
            log.write("".join("E/Unity(4243): NullReferenceException: Object reference not set to an instance of an object.\n"
                              f"  at Game.{place}.UpdateTick () [0x00000] in <00000000000000000000000000000000>:0 \n\n"
                              for _ in range(300) for place in ("Actors", "Fades")))
        time.sleep(0.1)
    if mode == "exit":
        sys.exit(0)
    if mode == "crash":
        sys.exit(3)
    if mode == "hang":
        time.sleep(600)
    while True:
        window(log)
        time.sleep(0.2)
