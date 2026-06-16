#!/usr/bin/env python3
import argparse
import collections
import csv
import sys
import time

import matplotlib.animation as animation
import matplotlib.pyplot as plt
import serial


def parse_args():
    parser = argparse.ArgumentParser(
        description="Visualiza em tempo real os dados CSV enviados pela FRDM-KL25Z."
    )
    parser.add_argument("port", help="Porta serial, ex: /dev/ttyACM0 ou COM5")
    parser.add_argument("--baud", type=int, default=115200, help="Baud rate da UART")
    parser.add_argument("--window", type=int, default=400, help="Numero de amostras no grafico")
    parser.add_argument(
        "--axis",
        choices=("x", "y", "z", "all"),
        default="x",
        help="Eixo exibido ou 'all' para X, Y e Z no mesmo grafico",
    )
    parser.add_argument("--save", help="Arquivo CSV opcional para registrar as amostras")
    parser.add_argument("--terminal", action="store_true", help="Mostra grafico simples no terminal")
    parser.add_argument("--debug", action="store_true", help="Imprime linhas cruas recebidas da serial")
    return parser.parse_args()


def parse_data_line(line_text):
    data_pos = line_text.find("DATA,")
    if data_pos < 0:
        return None

    row = line_text[data_pos:].split(",")
    if len(row) != 7:
        return None

    try:
        return {
            "row": row,
            "seq": int(row[1]),
            "timestamp_s": int(row[2]) / 1_000_000.0,
            "x": int(row[3]) / 1000.0,
            "y": int(row[4]) / 1000.0,
            "z": int(row[5]) / 1000.0,
            "filtered": int(row[6]),
        }
    except ValueError:
        return None


def selected_value(parsed, axis):
    if axis == "all":
        return parsed["x"]
    return parsed[axis]


def print_terminal_bar(parsed, axis, rate, lost_by_seq):
    value = selected_value(parsed, axis)
    width = 50
    min_value = -12.0
    max_value = 12.0
    clamped = max(min_value, min(max_value, value))
    pos = int((clamped - min_value) / (max_value - min_value) * (width - 1))
    bar = [" "] * width
    zero = int((0.0 - min_value) / (max_value - min_value) * (width - 1))
    bar[zero] = "|"
    bar[pos] = "*"
    if axis == "all":
        prefix = (
            f"seq={parsed['seq']:6d} X={parsed['x']:7.3f} "
            f"Y={parsed['y']:7.3f} Z={parsed['z']:7.3f}"
        )
    else:
        prefix = f"seq={parsed['seq']:6d} {axis.upper()}={value:7.3f} m/s^2"

    print(
        f"\r{prefix} taxa~{rate:6.1f} Hz "
        f"perdidas={lost_by_seq:4d} FIR={parsed['filtered']} [{''.join(bar)}]",
        end="",
        flush=True,
    )


def run_terminal(ser, args, writer):
    samples = collections.deque(maxlen=args.window)
    pc_rates = collections.deque(maxlen=50)
    lost_by_seq = 0
    last_seq = None
    last_draw = 0.0

    print("Aguardando DATA pela serial... Ctrl+C para sair.")

    while True:
        raw = ser.readline()
        if not raw:
            continue

        line_text = raw.decode("utf-8", errors="replace").strip()
        if args.debug:
            print(f"\n{line_text}", flush=True)

        if "STATS," in line_text:
            print(f"\n{line_text[line_text.find('STATS,'):]}", flush=True)
            continue

        parsed = parse_data_line(line_text)
        if parsed is None:
            continue

        seq = parsed["seq"]
        if last_seq is not None and seq != last_seq + 1:
            lost_by_seq += max(0, seq - last_seq - 1)
        last_seq = seq

        samples.append((parsed["timestamp_s"], selected_value(parsed, args.axis)))
        if len(samples) >= 2:
            dt = samples[-1][0] - samples[0][0]
            if dt > 0:
                pc_rates.append((len(samples) - 1) / dt)

        if writer:
            writer.writerow(parsed["row"][1:])

        now = time.monotonic()
        if now - last_draw >= 0.05:
            rate = sum(pc_rates) / len(pc_rates) if pc_rates else 0.0
            print_terminal_bar(parsed, args.axis, rate, lost_by_seq)
            last_draw = now


def main():
    args = parse_args()
    ser = serial.Serial(args.port, args.baud, timeout=0.05)

    samples = collections.deque(maxlen=args.window)
    pc_rates = collections.deque(maxlen=50)
    lost_by_seq = 0
    last_seq = None
    received_lines = 0
    parsed_data = 0
    csv_file = None
    writer = None

    if args.save:
        csv_file = open(args.save, "w", newline="", encoding="utf-8")
        writer = csv.writer(csv_file)
        writer.writerow(
            ["seq", "timestamp_us", "x_milli_ms2", "y_milli_ms2", "z_milli_ms2", "filtered"]
        )

    if args.terminal:
        try:
            run_terminal(ser, args, writer)
        except KeyboardInterrupt:
            print()
        finally:
            ser.close()
            if csv_file:
                csv_file.close()
        return

    fig, ax = plt.subplots()
    if args.axis == "all":
        lines = {
            "x": ax.plot([], [], lw=1.4, label="X")[0],
            "y": ax.plot([], [], lw=1.4, label="Y")[0],
            "z": ax.plot([], [], lw=1.4, label="Z")[0],
        }
        ax.legend(loc="upper right")
    else:
        lines = {args.axis: ax.plot([], [], lw=1.4, label=args.axis.upper())[0]}
    ax.set_title("Acelerometro MMA8451Q em tempo real")
    ax.set_xlabel("tempo (s)")
    ax.set_ylabel("aceleracao (m/s^2)")
    ax.grid(True, alpha=0.25)
    status = ax.text(0.01, 0.98, "", transform=ax.transAxes, va="top")
    status.set_text("aguardando DATA pela serial...")

    def consume_serial():
        nonlocal lost_by_seq, last_seq, received_lines, parsed_data

        while True:
            raw = ser.readline()
            if not raw:
                break

            line_text = raw.decode("utf-8", errors="replace").strip()
            received_lines += 1
            if args.debug:
                print(line_text, flush=True)

            stats_pos = line_text.find("STATS,")

            parsed = parse_data_line(line_text)
            if parsed is not None:
                seq = parsed["seq"]
                filtered = parsed["filtered"]

                if last_seq is not None and seq != last_seq + 1:
                    lost_by_seq += max(0, seq - last_seq - 1)
                last_seq = seq
                parsed_data += 1

                samples.append(
                    (
                        parsed["timestamp_s"],
                        parsed["x"],
                        parsed["y"],
                        parsed["z"],
                        filtered,
                    )
                )

                if len(samples) >= 2:
                    dt = samples[-1][0] - samples[0][0]
                    if dt > 0:
                        pc_rates.append((len(samples) - 1) / dt)

                if writer:
                    writer.writerow(parsed["row"][1:])

            elif stats_pos >= 0:
                print(line_text[stats_pos:], flush=True)

    def update(_frame):
        consume_serial()

        if not samples:
            status.set_text(
                f"aguardando DATA pela serial... linhas recebidas={received_lines}"
            )
            return (*lines.values(), status)

        t0 = samples[0][0]
        xs = [sample[0] - t0 for sample in samples]
        if args.axis == "all":
            lines["x"].set_data(xs, [sample[1] for sample in samples])
            lines["y"].set_data(xs, [sample[2] for sample in samples])
            lines["z"].set_data(xs, [sample[3] for sample in samples])
        else:
            sample_index = {"x": 1, "y": 2, "z": 3}[args.axis]
            lines[args.axis].set_data(xs, [sample[sample_index] for sample in samples])

        ax.relim()
        ax.autoscale_view()

        rate = sum(pc_rates) / len(pc_rates) if pc_rates else 0.0
        filtered = samples[-1][4]
        status.set_text(
            f"amostras={parsed_data}  taxa~{rate:.1f} Hz  perdidas(seq)={lost_by_seq}  FIR={filtered}"
        )
        return (*lines.values(), status)

    try:
        ani = animation.FuncAnimation(fig, update, interval=50, blit=False)
        plt.show()
    except KeyboardInterrupt:
        pass
    finally:
        ser.close()
        if csv_file:
            csv_file.close()


if __name__ == "__main__":
    try:
        main()
    except serial.SerialException as exc:
        print(f"Erro serial: {exc}", file=sys.stderr)
        sys.exit(1)
