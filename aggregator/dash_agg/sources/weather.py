"""Open-Meteo forecast + air quality (no key). US AQI scale, labelled as such on the device."""
import httpx

from . import Poller

FORECAST = "https://api.open-meteo.com/v1/forecast"
AIR = "https://air-quality-api.open-meteo.com/v1/air-quality"


def parse(forecast: dict, air: dict) -> dict:
    cur, daily = forecast["current"], forecast["daily"]
    out = {
        "temp": round(cur["temperature_2m"], 1),
        "hum": round(cur["relative_humidity_2m"]),
        "code": int(cur["weather_code"]),
        "hi": round(daily["temperature_2m_max"][0]),
        "lo": round(daily["temperature_2m_min"][0]),
        "rain": round(daily["precipitation_probability_max"][0] or 0),
    }
    # next hours (every 3 h from the coming hour): [hour, temp, code, rain%]
    hourly = forecast.get("hourly") or {}
    now = (cur.get("time") or "")[:13]  # "YYYY-MM-DDTHH"
    times = hourly.get("time") or []
    start = next((i for i, t in enumerate(times) if t[:13] > now), None)
    if start is not None:
        hrs = []
        for i in range(start, len(times), 3):
            hrs.append([int(times[i][11:13]), round(hourly["temperature_2m"][i]), int(hourly["weather_code"][i]),
                        round(hourly["precipitation_probability"][i] or 0)])
            if len(hrs) == 5:
                break
        out["hrs"] = hrs
    if daily.get("sunrise") and daily.get("sunset"):
        out["sun"] = [daily["sunrise"][0][11:16], daily["sunset"][0][11:16]]
    acur = (air or {}).get("current") or {}
    if acur.get("us_aqi") is not None:
        out["aqi"] = round(acur["us_aqi"])
        out["pm25"] = round(acur.get("pm2_5") or 0)
    return out


class WeatherSource(Poller):
    name = "weather"
    interval = 900.0

    def __init__(self, settings):
        super().__init__(settings)
        self.lat = settings.float("WEATHER_LAT", 26.14)
        self.lon = settings.float("WEATHER_LON", 91.74)

    async def poll(self, state):
        common = {"latitude": self.lat, "longitude": self.lon, "timezone": "Asia/Kolkata"}
        async with httpx.AsyncClient(timeout=15) as c:
            f = await c.get(FORECAST, params={**common, "forecast_days": 2,
                                              "hourly": "temperature_2m,weather_code,precipitation_probability",
                                              "current": "temperature_2m,relative_humidity_2m,weather_code",
                                              "daily": "temperature_2m_max,temperature_2m_min,precipitation_probability_max,sunrise,sunset"})
            f.raise_for_status()
            air = None
            try:
                a = await c.get(AIR, params={**common, "current": "us_aqi,pm2_5"})
                a.raise_for_status()
                air = a.json()
            except httpx.HTTPError:
                pass  # weather without AQI is still useful
        state.merge_section("ambient", parse(f.json(), air))
