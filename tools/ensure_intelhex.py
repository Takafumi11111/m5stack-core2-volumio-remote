# 書き込みの道具（esptool 4.9）が使う intelhex が PlatformIO の Python に無いと、
# 「No module named 'intelhex'」で組み立てが止まる。無いときだけ、PlatformIO の Python に1回入れる。
Import("env")  # noqa: F821  （PlatformIO が渡す）

try:
    import intelhex  # noqa: F401
except ImportError:
    env.Execute("$PYTHONEXE -m pip install --quiet intelhex==2.3.0")  # noqa: F821
