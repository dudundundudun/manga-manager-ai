"""Manual A10 measurement, on temporary data only. Run with PYTHONPATH=src."""
from io import BytesIO
from pathlib import Path
import tempfile
from time import perf_counter
import tracemalloc

from PIL import Image
from manga_manager_ai.core.scanner import scan, Cancelled
from manga_manager_ai.storage import Store


def benchmark(folder):
    library = folder / "test"
    image = BytesIO()
    Image.new("RGB", (4, 4), "blue").save(image, "PNG")
    data = image.getvalue()
    for i in range(500):
        chapter = library / f"Book {i // 10}" / f"Ch. {i % 10 + 1}"
        chapter.mkdir(parents=True)
        for j in range(100):
            (chapter / f"{j+1}.png").write_bytes(data)
    print("500 chapters, 50,000 PNG, bytes per file:", len(data), flush=True)
    store = Store(folder / "data" / "bench.db")
    tracemalloc.start()
    try:
        for iteration in (1, 2):
            start = perf_counter()
            result = scan([library], previous=store.items())
            store.save_scan(result)
            elapsed = perf_counter() - start
            assert len(result.items) == 500 and not result.errors
            print(f"{iteration}: {elapsed:.3f}s, {result.cached} cached, "
                  f"Python heap peak {tracemalloc.get_traced_memory()[1]/2**20:.1f} MiB", flush=True)
            del result
            tracemalloc.reset_peak()
        cancelled = 0

        def progress(n, total, msg):
            nonlocal cancelled
            if n > 10:
                cancelled = perf_counter()

        def check():
            if cancelled:
                raise Cancelled()

        try:
            scan([library], progress=progress, check=check)
        except Cancelled:
            print(f"Cancellation at progress callback: {(perf_counter()-cancelled)*1000:.3f} ms")
    finally:
        store.close()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        benchmark(Path(tmp))
