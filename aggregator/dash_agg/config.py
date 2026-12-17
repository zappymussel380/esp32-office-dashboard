"""Settings from /etc/dash/.env (KEY=VALUE lines). Environment variables override the file."""
import os
from dataclasses import dataclass, field

ENV_PATH = os.environ.get("DASH_ENV", "/etc/dash/.env")


def _read_env(path: str) -> dict:
    out = {}
    try:
        with open(path) as f:
            for line in f:
                line = line.strip()
                if line and not line.startswith("#") and "=" in line:
                    k, v = line.split("=", 1)
                    out[k.strip()] = v.strip().strip('"')
    except FileNotFoundError:
        pass
    return out


@dataclass
class Settings:
    raw: dict = field(default_factory=dict)

    def get(self, key: str, default: str = "") -> str:
        return os.environ.get(key, self.raw.get(key, default))

    def int(self, key: str, default: int) -> int:
        try:
            return int(self.get(key, str(default)))
        except ValueError:
            return default

    def float(self, key: str, default: float) -> float:
        try:
            return float(self.get(key, str(default)))
        except ValueError:
            return default

    @property
    def device_token(self) -> str:
        return self.get("DEVICE_TOKEN")

    @property
    def data_dir(self) -> str:
        return self.get("DASH_DATA_DIR", "/var/lib/dash-agg")

    @property
    def sources(self) -> list[str]:
        return [s.strip() for s in self.get("DASH_SOURCES", "mock").split(",") if s.strip()]


def load() -> Settings:
    return Settings(_read_env(ENV_PATH))
