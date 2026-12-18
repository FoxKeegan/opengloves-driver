# Rewrites the Windows-specific defaults in default.vrsettings for the Linux build (run after resources are copied).
#   cmake -DSETTINGS_FILE=<path> -P LinuxDefaultSettings.cmake
file(READ "${SETTINGS_FILE}" CONTENT)
string(REPLACE [["left_port": "\\\\.\\COM4"]] [["left_port": "/dev/ttyUSB0"]] CONTENT "${CONTENT}")
string(REPLACE [["right_port": "\\\\.\\COM5"]] [["right_port": "/dev/ttyUSB1"]] CONTENT "${CONTENT}")
string(REPLACE [["right_name": "lucidgloves-right"
  },]] [["right_name": "lucidgloves-right",
    "rfcomm_channel": 0 //title:RFCOMM channel (0 = auto)
  },]] CONTENT "${CONTENT}")
file(WRITE "${SETTINGS_FILE}" "${CONTENT}")
