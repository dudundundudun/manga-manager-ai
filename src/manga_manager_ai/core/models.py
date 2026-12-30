"""Local language-model profiles. Discovery only inspects known model directories."""
from dataclasses import dataclass
from pathlib import Path
import os
import re


@dataclass(frozen=True)
class Profile:
    name: str
    purpose: str
    family: str
    size: str
    ollama: bool = False
    variant: str = ""

    @property
    def engine(self):
        return "Ollama" if self.ollama else "Unsloth"


PROFILES = {
    "qwen27": Profile("Qwen 27B", "основная", "qwen", "27b"),
    "qwen35": Profile("Qwen4 35B A3B", "Heretic v3 · UD-Q4_K_XL", "qwen4", "35b",
                      variant="heretic-v3-ud-q4_k_xl"),
    "gemma26": Profile("Gemma 4 26B", "альтернатива", "gemma", "26b"),
    "qwen7": Profile("Qwen2.5 7B", "быстрая", "qwen2.5", "7b"),
    "ollama7": Profile("Qwen2.5 7B", "совместимость", "qwen2.5", "7b", True),
}
DEFAULT = "qwen27"


class ModelError(Exception):
    pass


def weight_files(file):
    """llama.cpp opens all numbered shards when given the first one."""
    match = re.fullmatch(r"(.+)-([0-9]{5})-of-([0-9]{5})\.gguf", file.name, re.I)
    if not match:
        return (file,)
    index, count = int(match[2]), int(match[3])
    if not 1 <= index <= count <= 128:
        raise ModelError("Проверьте номера файлов составной модели GGUF.")
    return tuple(file.with_name(f"{match[1]}-{i:05d}-of-{count:05d}.gguf")
                 for i in range(1, count + 1))


def server_exe():
    return Path.home() / ".unsloth/llama.cpp/build/bin/Release/llama-server.exe"


def server_env():
    # Unsloth Studio normally prepares CUDA itself. Avoid a global PATH change.
    env = os.environ.copy()
    torch = Path.home() / ".unsloth/studio/unsloth_studio/Lib/site-packages/torch/lib"
    if torch.is_dir():
        env["PATH"] = str(torch) + os.pathsep + env.get("PATH", "")
    return env


def model_files():
    home = Path.home()
    for root, pattern in [
        (home / ".lmstudio/models", "*.gguf"),
        (home / ".lmstudio/models", "*/*.gguf"),
        (home / ".lmstudio/models", "*/*/*.gguf"),
        (home / ".cache/huggingface/hub", "models--*/snapshots/*/*.gguf"),
        (home / ".ollama/models/.studio_links", "*/*.gguf"),
        (home / "Documents/Codex/Unsloth Models", "*/*/*.gguf"),
    ]:
        for file in sorted(root.glob(pattern)):
            lower = file.name.lower()
            if (
                file.is_file()
                and not lower.startswith(("mmproj", "mtp-", "projector", "whisper"))
                and not any(tok in lower for tok in ("-asr-", "_asr_", "embed", "rerank", "-tts-", "_tts_"))
            ):
                yield file


def discover_paths():
    paths = {}
    for file in model_files():
        try:
            parts = weight_files(file)
        except ModelError:
            continue
        if file != parts[0] or not all(p.is_file() for p in parts):
            continue
        for key, profile in PROFILES.items():
            name = file.name.casefold().replace("qwen2-5", "qwen2.5").replace("gemma-4", "gemma4")
            if (profile.family in name and re.search(r"(?<!\d)" + profile.size + r"(?!\d)", name)
                    and profile.variant in name and not (profile.ollama and len(parts) > 1)):
                paths.setdefault(key, str(file))
    return paths


@dataclass(frozen=True)
class LocalModel:
    key: str
    path: str

    @property
    def profile(self):
        return PROFILES[self.key]

    @property
    def name(self):
        return self.profile.name

    @property
    def first_file(self):
        return str(weight_files(Path(self.path))[0])

    def identity(self):
        file = Path(self.path)
        if (not self.path or not file.is_absolute() or file.suffix.lower() != ".gguf"
                or file.as_posix().startswith("//") or any(c in self.path for c in '\n\r"')):
            raise ModelError(f"Укажите локальный GGUF для {self.name}.")
        parts = weight_files(file)
        if self.profile.ollama and len(parts) != 1:
            raise ModelError("Для Ollama выберите одиночный GGUF.")
        stamps = []
        for index, part in enumerate(parts, 1):
            try:
                with part.open("rb") as stream:
                    head = stream.read(8192)
                stat = part.stat()
            except OSError as exc:
                raise ModelError(f"Недоступен файл GGUF {index} из {len(parts)}. Проверьте папку модели.") from exc
            if not head.startswith(b"GGUF"):
                raise ModelError(f"Повреждён заголовок GGUF {index} из {len(parts)}.")
            if index == 1:
                header = head.lower()
            # Secondary shards contain split metadata, but no model family.
            for field, expected in ((b"split.no", index - 1), (b"split.count", len(parts))):
                prefix = field + b"\x02\x00\x00\x00"  # GGUF_TYPE_UINT16
                if prefix in head and prefix + expected.to_bytes(2, "little") not in head:
                    raise ModelError(f"Неверный номер или число частей GGUF в файле {index}.")
            stamps.append((str(part), stat.st_size, stat.st_mtime_ns, stat.st_ino))
        marker = rb"(?<!\d)" + self.profile.size.encode() + rb"(?!\d)"
        if (self.profile.family.encode() not in header or self.profile.variant not in file.name.casefold()
                or not re.search(marker, header) or file.name.lower().startswith(("mtp-", "mmproj"))):
            raise ModelError(f"Проверьте файл модели. Ожидается GGUF с весами {self.name}.")
        fingerprint = stamps[0] if len(stamps) == 1 else tuple(stamps)
        if self.profile.ollama:
            # Reuse confirmed 0.5 responses only with the same 7B Ollama file.
            return fingerprint
        try:
            engine = server_exe().stat()
        except OSError as exc:
            raise ModelError("Сервер Unsloth не найден. Выберите Qwen2.5 7B с Ollama или проверку без ИИ.") from exc
        return ("unsloth-v1", self.key, engine.st_size, engine.st_mtime_ns, fingerprint)


def resolve(value):
    # In 0.5 callers supplied a standalone Ollama GGUF path.
    return value if isinstance(value, LocalModel) else LocalModel("ollama7", str(value))
