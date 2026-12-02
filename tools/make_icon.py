from pathlib import Path
import struct


def validate_size(size):
    if isinstance(size, bool) or not isinstance(size, int) or not 1 <= size <= 256:
        raise ValueError("La resolucion del ICO debe ser un entero entre 1 y 256")


def lerp(a, b, t):
    t = 0.0 if t < 0.0 else (1.0 if t > 1.0 else t)
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def sky_color(t):
    # Atardecer Vice (GTA VI): noche -> violeta -> magenta -> naranja.
    stops = (
        (0.00, (21, 7, 38)),
        (0.22, (42, 14, 78)),
        (0.45, (109, 20, 102)),
        (0.70, (176, 30, 108)),
        (0.90, (255, 90, 99)),
        (1.00, (255, 122, 47)),
    )
    if t <= stops[0][0]:
        return stops[0][1]
    for i in range(len(stops) - 1):
        t0, c0 = stops[i]
        t1, c1 = stops[i + 1]
        if t <= t1:
            span = t1 - t0
            return lerp(c0, c1, (t - t0) / span if span > 0 else 1.0)
    return stops[-1][1]


def make_bitmap(size):
    validate_size(size)

    px = bytearray()
    and_mask = bytearray()
    mask_row_bytes = ((size + 31) // 32) * 4
    cx = cy = size / 2.0

    # Placa redondeada con el atardecer Vice y sol retro de rayas.
    badge_half = size * 0.46
    corner = size * 0.18
    horizon_y = size * 0.63
    sun_cx = cx
    sun_cy = horizon_y
    sun_r = size * 0.21
    border = 1.0 if size < 24 else 1.5

    # Detalles solo cuando el px lo permite (como el icono original).
    stars = ()
    if size >= 48:
        stars = (
            (0.20, 0.14), (0.78, 0.10), (0.62, 0.24), (0.33, 0.32),
        )

    for y in reversed(range(size)):
        mask_row = bytearray(mask_row_bytes)
        for x in range(size):
            px_x = x + 0.5
            px_y = y + 0.5
            rx = abs(px_x - cx)
            ry = abs(px_y - cy)
            in_badge = rx <= badge_half and ry <= badge_half
            if in_badge and rx > badge_half - corner and ry > badge_half - corner:
                ddx = rx - (badge_half - corner)
                ddy = ry - (badge_half - corner)
                if ddx * ddx + ddy * ddy > corner * corner:
                    in_badge = False

            col = None
            if in_badge:
                # Cielo o mar segun la altura.
                if px_y <= horizon_y:
                    col = sky_color(px_y / horizon_y)
                else:
                    col = lerp((20, 8, 38), (9, 3, 18),
                               (px_y - horizon_y) / (size - horizon_y))

                # Sol retro: disco calido con franjas que se abren hacia abajo.
                d = ((px_x - sun_cx) ** 2 + (px_y - sun_cy) ** 2) ** 0.5
                if d <= sun_r:
                    rel = (px_y - sun_cy) / sun_r
                    stripe = False
                    if rel > 0.05 and size >= 24:
                        period = sun_r * (0.28 + 0.62 * max(0.0, rel))
                        phase = (px_y - sun_cy) - sun_r * 0.05
                        stripe = (phase % period) < period * 0.45
                    if not stripe:
                        col = lerp((255, 214, 110), (255, 90, 58),
                                   (rel + 1.0) / 2.0)

                # Estrellas del cielo alto.
                if size >= 48 and px_y < horizon_y * 0.55:
                    for sx, sy in stars:
                        if abs(px_x - sx * size) <= 0.6 and \
                                abs(px_y - sy * size) <= 0.6:
                            col = (245, 237, 255)

                # Anillo de neon del borde: magenta arriba, naranja abajo.
                edge = (rx > badge_half - border) or (ry > badge_half - border)
                if rx > badge_half - corner and ry > badge_half - corner:
                    ddx = rx - (badge_half - corner)
                    ddy = ry - (badge_half - corner)
                    ring_r = (ddx * ddx + ddy * ddy) ** 0.5
                    if corner - ring_r <= border:
                        edge = True
                if edge:
                    col = lerp((255, 45, 120), (255, 122, 47),
                               px_y / size)

            if col is None:
                px += bytes((0, 0, 0, 0))
                mask_row[x // 8] |= 0x80 >> (x % 8)
            else:
                px += bytes((col[2], col[1], col[0], 255))
        and_mask += mask_row

    header_size = 40
    bih = struct.pack('<IIIHHIIIIII',
        header_size, size, size*2, 1, 32, 0,
        0, 0, 0, 0, 0)
    return bih + bytes(px) + bytes(and_mask)


def build_ico(path, sizes):
    sizes = tuple(sizes)
    if not sizes or len(sizes) > 0xFFFF:
        raise ValueError("El ICO debe contener entre 1 y 65535 resoluciones")

    total_size = 6 + 16*len(sizes)
    for size in sizes:
        validate_size(size)
        mask_row_bytes = ((size + 31) // 32) * 4
        total_size += 40 + size*size*4 + mask_row_bytes*size
        if total_size > 0xFFFFFFFF:
            raise ValueError("El ICO excede el limite de offsets de 32 bits")

    images = []
    for s in sizes:
        bmp = make_bitmap(s)
        images.append((s, bmp))

    header = struct.pack('<HHH', 0, 1, len(images))
    offset = 6 + 16*len(images)
    entries = b''
    data = b''
    for s, bmp in images:
        w = 0 if s == 256 else s
        h = 0 if s == 256 else s
        entries += struct.pack('<BBBBHHII',
            w, h, 0, 0, 1, 32, len(bmp), offset)
        data += bmp
        offset += len(bmp)

    with open(path, 'wb') as f:
        f.write(header + entries + data)


if __name__ == '__main__':
    # Genera el icono de la aplicacion en resources/app.ico (7 tamanos).
    output = Path(__file__).resolve().parent.parent / 'resources' / 'app.ico'
    build_ico(output,
              [16, 24, 32, 48, 64, 128, 256])
