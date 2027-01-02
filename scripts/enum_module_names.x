# enum_module_names.x — 枚举全部内置模块的公开导出名（供 gen_usage_table.py --check 交叉校验）
# 用法：xen run scripts/enum_module_names.x ；输出「模块名\t名字列表」每行一个模块
import sys
import system
import os
import math
import json
import time
import random
import re
import hashlib
import base64
import binascii
import uuid
import struct
import csv
import pathlib
import collections
import itertools
import functools
import statistics
import heapq
import bisect
import string
import textwrap
import datetime
import shutil
import sql
import registry
import peg
import quote
import cordis
import util
import proxy
import buildgraph
import incremental
import sourcemap
import ast
import tokenize
import cmd
import argparse
import ffi
import urllib
import app

mods = {"sys": sys, "system": system, "os": os, "math": math, "json": json, "time": time,
        "random": random, "re": re, "hashlib": hashlib, "base64": base64, "binascii": binascii,
        "uuid": uuid, "struct": struct, "csv": csv, "pathlib": pathlib, "collections": collections,
        "itertools": itertools, "functools": functools, "statistics": statistics, "heapq": heapq,
        "bisect": bisect, "string": string, "textwrap": textwrap, "datetime": datetime,
        "shutil": shutil, "sql": sql, "registry": registry, "peg": peg, "quote": quote,
        "cordis": cordis, "util": util, "proxy": proxy, "buildgraph": buildgraph,
        "incremental": incremental, "sourcemap": sourcemap, "ast": ast, "tokenize": tokenize,
        "cmd": cmd, "argparse": argparse, "ffi": ffi, "urllib": urllib, "app": app}

for k in sorted(mods.keys()):
    names = sorted([n for n in dir(mods[k]) if not n.startswith("_")])
    print(k + "\t" + " ".join(names))
print("os.path\t" + " ".join(sorted([n for n in dir(os.path) if not n.startswith("_")])))
