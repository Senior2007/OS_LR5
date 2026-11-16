"""Build two PNG plots from the raw benchmark CSV. Requires Pillow."""
import argparse
import csv
import math
import os
from collections import defaultdict
from pathlib import Path
from statistics import mean

from PIL import Image, ImageDraw, ImageFont

FONT_DIRS = [
    Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts",
    Path("/System/Library/Fonts/Supplemental"),
    Path("/usr/share/fonts/truetype/dejavu"),
]


def font(size):
    for directory in FONT_DIRS:
        for name in ("arial.ttf", "Arial.ttf", "DejaVuSans.ttf"):
            path = directory / name
            if path.is_file():
                return ImageFont.truetype(str(path), size)
    raise RuntimeError("Install Arial or DejaVu Sans with Cyrillic glyphs")


def plot(groups, key, title, unit, divisor, output):
    image = Image.new("RGB", (1200, 580), "white")
    draw = ImageDraw.Draw(image)
    small, regular, heading = font(23), font(27), font(33)
    ink, grid, blue = "#202020", "#d9d9d9", "#254472"
    draw.text((600, 43), title, font=heading, fill=ink, anchor="mm")
    draw.text((105, 93), unit, font=regular, fill=ink, anchor="lm")
    left, right, top, bottom = 112, 1110, 128, 460
    values = {x: [float(row[key]) / divisor for row in rows] for x, rows in groups.items()}
    maximum = max(max(items) for items in values.values())
    magnitude = 10 ** math.floor(math.log10(maximum / 4)) if maximum else 1
    step = math.ceil(maximum / 4 / magnitude) * magnitude or 1
    ceiling = step * 4
    low, high = min(values), max(values)

    def x_pixel(x):
        return 600 if low == high else 205 + (x - low) * 810 / (high - low)

    def y_pixel(y):
        return bottom - y * (bottom - top) / ceiling

    for tick in range(5):
        y = y_pixel(step * tick)
        draw.line((left, y, right, y), fill=grid, width=2)
        label = f"{step * tick:.8g}".replace(".", ",")
        draw.text((left - 14, y), label, font=small, fill=ink, anchor="rm")
    draw.line((left, top, left, bottom, right, bottom), fill=ink, width=2)

    points = [(x_pixel(x), y_pixel(mean(items))) for x, items in sorted(values.items())]
    if len(points) > 1:
        draw.line(points, fill=blue, width=4)
    for x, items in sorted(values.items()):
        px, center = x_pixel(x), y_pixel(mean(items))
        upper, lower = y_pixel(max(items)), y_pixel(min(items))
        draw.line((px, upper, px, lower), fill=blue, width=3)
        for edge in (upper, lower):
            draw.line((px - 9, edge, px + 9, edge), fill=blue, width=3)
        draw.ellipse((px - 7, center - 7, px + 7, center + 7), fill=blue)
        draw.text((px, bottom + 24), str(x), font=small, fill=ink, anchor="mm")
    draw.text((600, 521), "Число клиентов, чел.", font=regular, fill=ink, anchor="mm")
    draw.text((600, 555), "Точка — среднее, отрезок — минимум и максимум",
              font=small, fill=ink, anchor="mm")
    image.save(output, dpi=(180, 180))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path)
    parser.add_argument("output", type=Path)
    options = parser.parse_args()
    groups = defaultdict(list)
    with options.csv.open(encoding="utf-8-sig", newline="") as file:
        for row in csv.DictReader(file):
            if int(row["errors"]) or int(row["timeouts"]) or row["successful"] != row["expected"]:
                raise ValueError(f"Unsuccessful run: {row['run_id']}")
            groups[int(row["clients"])].append(row)
    if not groups:
        raise ValueError("No measurements")
    options.output.mkdir(parents=True, exist_ok=True)
    plot(groups, "elapsed_ms", "Время выполнения серии", "Время, мс", 1, options.output / "elapsed.png")
    plot(groups, "deliveries_per_second", "Суммарная скорость рассылки",
         "Скорость, тыс. доставок/с", 1000, options.output / "throughput.png")


if __name__ == "__main__":
    main()
