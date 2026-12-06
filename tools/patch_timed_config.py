# -*- coding: utf-8 -*-
"""把定时节奏的两档区间写进 config/app_config.json（纯 LF、UTF-8 无 BOM）。

   平时（工作日 / 调休补班 / API 高峰）: 30 分钟 - 4 小时  -> 1800 .. 14400
   节假日（法定 + 配置允许时的周末）:      3 分钟 - 8 分钟  -> 180 .. 480
"""
import io
import json
import collections

PATH = "config/app_config.json"

with io.open(PATH, "r", encoding="utf-8-sig") as f:
    data = json.load(f, object_pairs_hook=collections.OrderedDict)

data["timed_min_interval_sec"] = 1800
data["timed_max_interval_sec"] = 14400
data["timed_holiday_min_interval_sec"] = 180
data["timed_holiday_max_interval_sec"] = 480
data["timed_holiday_enabled"] = True
data["timed_weekend_as_holiday"] = True
data.setdefault("deepseek_peak_window_sec", 900)
data.setdefault("diary_hhmm", "23:59")
data.setdefault("diary_enabled", True)

text = json.dumps(data, ensure_ascii=False, indent=2) + "\n"
with io.open(PATH, "w", encoding="utf-8", newline="\n") as f:
    f.write(text)

# 回读校验
with io.open(PATH, "r", encoding="utf-8") as f:
    back = json.load(f)
print({k: v for k, v in back.items() if k.startswith(("timed", "diary", "deepseek_peak"))})
