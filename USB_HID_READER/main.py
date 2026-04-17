import queue
import sys
from collections import deque
from datetime import datetime

import hid
from PyQt6.QtCore import QPointF, QRect, Qt, QThread, pyqtSignal
from PyQt6.QtGui import QColor, QFont, QPainter, QPainterPath, QPen
from PyQt6.QtWidgets import (
    QApplication,
    QComboBox,
    QFrame,
    QGroupBox,
    QHBoxLayout,
    QLabel,
    QMainWindow,
    QMessageBox,
    QPushButton,
    QSlider,
    QSizePolicy,
    QTextEdit,
    QVBoxLayout,
    QWidget,
)


def format_frequency_hz(freq_hz: float) -> str:
    abs_hz = abs(freq_hz)

    if abs_hz >= 1_000_000:
        value = freq_hz / 1_000_000.0
        text = f"{value:.6f}".rstrip("0").rstrip(".")
        if text == "-0":
            text = "0"
        return f"{text} MHz"

    if abs_hz >= 1_000:
        value = freq_hz / 1_000.0
        text = f"{value:.3f}".rstrip("0").rstrip(".")
        if text == "-0":
            text = "0"
        return f"{text} kHz"

    text = f"{freq_hz:.3f}".rstrip("0").rstrip(".")
    if text == "-0":
        text = "0"
    return f"{text} Hz"


def format_gate_label(gate_label: str) -> str:
    if gate_label is None:
        return "--"
    text = str(gate_label).strip()
    if text.endswith("s") and not text.endswith(" s"):
        return f"{text[:-1]} s"
    return text


class HIDReaderThread(QThread):
    data_received = pyqtSignal(str)
    sample_received = pyqtSignal(object)
    error_occurred = pyqtSignal(str)

    def __init__(self, device_path: bytes):
        super().__init__()
        self.device_path = device_path
        self.is_running = True
        self.active_device = None
        self._rx_buffer = bytearray()
        self._tx_queue = queue.Queue()

    @staticmethod
    def _to_int(text: str):
        try:
            return int(text.strip())
        except (ValueError, TypeError, AttributeError):
            return None

    @classmethod
    def _try_parse_sample(cls, decoded_line: str):
        line = decoded_line.strip()
        if not line:
            return None

        parts = [part.strip() for part in line.split(",")]
        if len(parts) != 5:
            return None

        tag = "S"
        seq = None
        tick_ms = None
        freq_hz = None
        gate_index = None

        if parts[0].startswith("@") and len(parts[0]) >= 2:
            tag = parts[0][1].upper()
            seq = cls._to_int(parts[1])
            tick_ms = cls._to_int(parts[2])
            freq_hz = cls._to_int(parts[3])
            gate_index = cls._to_int(parts[4])
        else:
            seq = cls._to_int(parts[1])
            tick_ms = cls._to_int(parts[2])
            freq_hz = cls._to_int(parts[3])
            gate_index = cls._to_int(parts[4])
            if parts[0]:
                maybe_tag = parts[0][0].upper()
                if maybe_tag.isalpha():
                    tag = maybe_tag

        if None in (seq, tick_ms, freq_hz, gate_index):
            return None

        gate_map = {0: "0.1s", 1: "1s", 2: "10s"}

        return {
            "tag": tag,
            "seq": seq,
            "tick_ms": tick_ms,
            "freq_hz": freq_hz,
            "gate_index": gate_index,
            "gate_label": gate_map.get(gate_index, str(gate_index)),
        }

    def run(self):
        try:
            self.active_device = hid.device()
            self.active_device.open_path(self.device_path)
            self.active_device.set_nonblocking(1)

            while self.is_running:
                self._flush_pending_commands()
                data_payload = self.active_device.read(64)

                if data_payload:
                    raw_bytes = bytes(data_payload)
                    trimmed_bytes = raw_bytes.rstrip(b"\x00")
                    if not trimmed_bytes:
                        continue

                    self._rx_buffer.extend(trimmed_bytes)
                    self._rx_buffer = self._rx_buffer.replace(b"\r", b"\n")

                    while True:
                        newline_index = self._rx_buffer.find(b"\n")
                        if newline_index < 0:
                            if len(self._rx_buffer) > 512:
                                self._rx_buffer.clear()
                            break

                        line_bytes = bytes(self._rx_buffer[:newline_index]).strip()
                        del self._rx_buffer[: newline_index + 1]

                        if not line_bytes:
                            continue

                        decoded_text = line_bytes.decode("utf-8", errors="replace")
                        timestamp = datetime.now().strftime("%H:%M:%S")
                        self.data_received.emit(f"[{timestamp}] {decoded_text}")

                        sample = self._try_parse_sample(decoded_text)
                        if sample is not None:
                            self.sample_received.emit(sample)
                else:
                    self.msleep(10)

        except Exception as exc:
            self.error_occurred.emit(f"Hardware Exception: {exc}")
        finally:
            if self.active_device:
                try:
                    self.active_device.close()
                except Exception:
                    pass

    def enqueue_command(self, command: str):
        if command is None:
            return

        cmd = command.strip()
        if not cmd:
            return

        self._tx_queue.put(cmd)

    def _flush_pending_commands(self):
        if self.active_device is None:
            return

        for _ in range(4):
            try:
                command = self._tx_queue.get_nowait()
            except queue.Empty:
                break

            self._write_command(command)

    def _write_command(self, command: str):
        payload = (command + "\r\n").encode("ascii", errors="ignore")[:64]

        report_no_id = bytearray(64)
        report_no_id[: len(payload)] = payload

        try:
            written = self.active_device.write(report_no_id)
            if isinstance(written, int) and written > 0:
                return
        except Exception:
            pass

        report_with_id = bytearray(65)
        report_with_id[0] = 0
        report_with_id[1 : 1 + len(payload)] = payload
        self.active_device.write(report_with_id)

    def stop_reading(self):
        self.is_running = False
        self.wait()


class FrequencyPlotWidget(QWidget):
    def __init__(self, max_points: int = 6000, parent=None):
        super().__init__(parent)
        self._points = deque(maxlen=max_points)
        self._window_seconds = 20.0
        self._auto_axis = True
        self._manual_hz_per_div = 80.0
        self.setMinimumHeight(240)

    def clear(self):
        self._points.clear()
        self.update()

    def add_point(self, timestamp_s: float, freq_hz: float):
        self._points.append((float(timestamp_s), float(freq_hz)))
        self.update()

    def last_time(self) -> float:
        if not self._points:
            return 0.0
        return self._points[-1][0]

    def set_window_seconds(self, seconds: float):
        self._window_seconds = max(2.0, min(300.0, float(seconds)))
        self.update()

    def set_axis_auto(self, enabled: bool):
        self._auto_axis = bool(enabled)
        self.update()

    def set_manual_hz_per_div(self, hz_per_div: float):
        self._manual_hz_per_div = max(0.1, min(100_000.0, float(hz_per_div)))
        self.update()

    @staticmethod
    def _format_y(value: float) -> str:
        abs_value = abs(value)
        if abs_value >= 1_000_000:
            return f"{value:.0f}"
        if abs_value >= 100_000:
            return f"{value:.1f}"
        if abs_value >= 1000:
            return f"{value:.2f}"
        return f"{value:.3f}"

    def paintEvent(self, event):
        del event
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        chart_font = QFont(painter.font())
        chart_font.setPointSize(9)
        painter.setFont(chart_font)

        outer = self.rect().adjusted(0, 0, -1, -1)
        painter.fillRect(outer, QColor("#FFFFFF"))
        painter.setPen(QPen(QColor("#D9E2EE"), 1))
        painter.drawRect(outer)

        plot_rect = outer.adjusted(60, 14, -16, -34)
        if plot_rect.width() <= 0 or plot_rect.height() <= 0:
            return

        painter.fillRect(plot_rect, QColor("#FAFCFF"))

        if len(self._points) < 2:
            painter.setPen(QColor("#8EA1B8"))
            painter.drawText(
                plot_rect,
                Qt.AlignmentFlag.AlignCenter,
                "Waiting for frequency samples...",
            )
            return

        points = list(self._points)
        x_max = points[-1][0]
        x_min = max(0.0, x_max - self._window_seconds)

        start_index = 0
        for index, (time_value, _freq_value) in enumerate(points):
            if time_value >= x_min:
                start_index = max(0, index - 1)
                break

        visible_points = points[start_index:]
        if len(visible_points) < 2:
            visible_points = points[-2:]

        freqs = [freq for _time, freq in visible_points]
        y_divisions = 8
        if self._auto_axis:
            data_min = min(freqs)
            data_max = max(freqs)
            data_center = (data_min + data_max) * 0.5
            data_span = data_max - data_min
            if data_span <= 1e-9:
                data_span = max(abs(data_center) * 1e-6, 0.5)

            view_span = data_span * 1.35
            y_min = data_center - (view_span * 0.5)
            y_max = data_center + (view_span * 0.5)
        else:
            data_center = (min(freqs) + max(freqs)) * 0.5
            total_span = max(self._manual_hz_per_div * y_divisions, 0.5)
            y_min = data_center - (total_span * 0.5)
            y_max = data_center + (total_span * 0.5)

        if y_max <= y_min:
            y_max = y_min + 1.0

        x_divisions = 10

        grid_pen = QPen(QColor("#E6EDF6"), 1)
        grid_pen.setStyle(Qt.PenStyle.DashLine)
        painter.setPen(grid_pen)

        for step in range(y_divisions + 1):
            ratio = step / y_divisions
            y_pos = plot_rect.bottom() - (ratio * plot_rect.height())
            painter.drawLine(plot_rect.left(), int(y_pos), plot_rect.right(), int(y_pos))

        for step in range(x_divisions + 1):
            ratio = step / x_divisions
            x_pos = plot_rect.left() + (ratio * plot_rect.width())
            painter.drawLine(int(x_pos), plot_rect.top(), int(x_pos), plot_rect.bottom())

        painter.setPen(QColor("#6F839D"))
        for step in range(y_divisions + 1):
            ratio = step / y_divisions
            y_pos = plot_rect.bottom() - (ratio * plot_rect.height())
            value = y_min + (ratio * (y_max - y_min))
            label_rect = QRect(8, int(y_pos) - 9, 46, 18)
            painter.drawText(
                label_rect,
                Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter,
                self._format_y(value),
            )

        for step in range(x_divisions + 1):
            ratio = step / x_divisions
            x_pos = plot_rect.left() + (ratio * plot_rect.width())
            timestamp = x_min + (ratio * self._window_seconds)
            label = datetime.fromtimestamp(timestamp).strftime("%H:%M:%S")
            label_width = painter.fontMetrics().horizontalAdvance(label)
            painter.drawText(int(x_pos - (label_width / 2)), outer.bottom() - 8, label)

        def map_to_plot(time_value: float, freq_value: float) -> QPointF:
            x_ratio = (time_value - x_min) / max(self._window_seconds, 1e-6)
            x_ratio = max(0.0, min(1.0, x_ratio))
            y_ratio = (freq_value - y_min) / max(y_max - y_min, 1e-9)
            y_ratio = max(0.0, min(1.0, y_ratio))
            x_coord = plot_rect.left() + (x_ratio * plot_rect.width())
            y_coord = plot_rect.bottom() - (y_ratio * plot_rect.height())
            return QPointF(x_coord, y_coord)

        path = QPainterPath()
        for index, (time_value, freq_value) in enumerate(visible_points):
            point = map_to_plot(time_value, freq_value)
            if index == 0:
                path.moveTo(point)
            else:
                path.lineTo(point)

        painter.save()
        painter.setClipRect(plot_rect.adjusted(1, 1, -1, -1))
        painter.setPen(QPen(QColor("#2E73FA"), 2))
        painter.drawPath(path)

        last_point = map_to_plot(visible_points[-1][0], visible_points[-1][1])
        painter.setPen(QPen(Qt.GlobalColor.transparent))
        painter.setBrush(QColor("#2E73FA"))
        painter.drawEllipse(last_point, 3.5, 3.5)
        painter.restore()


class HIDMonitorWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle("HID Frequency Monitor")

        self.reader_thread = None
        self.gate_buttons = {}
        self._frame_count = 0
        self._plot_base_tick_ms = None
        self._plot_last_tick_ms = None
        self._plot_wall_start = None
        self._last_frequency_hz = None

        self._construct_ui()
        self._apply_theme()
        self._fit_to_screen()
        self._set_command_controls_enabled(False)
        self._set_connection_state(False)
        self._enumerate_hid_devices()

    def _construct_ui(self):
        central_widget = QWidget()
        self.setCentralWidget(central_widget)

        root_layout = QVBoxLayout(central_widget)
        root_layout.setContentsMargins(12, 12, 12, 12)
        root_layout.setSpacing(12)

        self.header_card = QFrame()
        self.header_card.setObjectName("headerCard")
        header_layout = QHBoxLayout(self.header_card)
        header_layout.setContentsMargins(20, 16, 20, 16)

        header_text_layout = QVBoxLayout()
        self.lbl_header_title = QLabel("HID Frequency Monitor")
        self.lbl_header_title.setObjectName("headerTitle")
        self.lbl_header_subtitle = QLabel("Real-time USB HID frequency measurement")
        self.lbl_header_subtitle.setObjectName("headerSubtitle")
        header_text_layout.addWidget(self.lbl_header_title)
        header_text_layout.addWidget(self.lbl_header_subtitle)
        header_layout.addLayout(header_text_layout, 1)

        status_layout = QHBoxLayout()
        status_layout.setSpacing(8)
        self.status_dot = QFrame()
        self.status_dot.setObjectName("statusDot")
        self.status_dot.setFixedSize(9, 9)
        self.lbl_status = QLabel("Idle")
        self.lbl_status.setObjectName("statusLabel")
        status_layout.addWidget(self.status_dot)
        status_layout.addWidget(self.lbl_status)
        header_layout.addLayout(status_layout)

        root_layout.addWidget(self.header_card)

        content_layout = QHBoxLayout()
        content_layout.setSpacing(12)
        root_layout.addLayout(content_layout, 1)

        left_panel = QWidget()
        left_panel.setFixedWidth(410)
        left_layout = QVBoxLayout(left_panel)
        left_layout.setContentsMargins(0, 0, 0, 0)
        left_layout.setSpacing(12)
        content_layout.addWidget(left_panel)

        right_panel = QWidget()
        right_layout = QVBoxLayout(right_panel)
        right_layout.setContentsMargins(0, 0, 0, 0)
        right_layout.setSpacing(12)
        content_layout.addWidget(right_panel, 1)

        device_box = QGroupBox()
        device_box.setObjectName("card")
        device_layout = QVBoxLayout(device_box)
        device_layout.setSpacing(10)
        device_layout.addWidget(self._make_card_title("Device Connection"))
        device_layout.addWidget(QLabel("HID Device"))

        self.combo_devices = QComboBox()
        self.combo_devices.setSizeAdjustPolicy(QComboBox.SizeAdjustPolicy.AdjustToContents)
        device_layout.addWidget(self.combo_devices)

        device_buttons = QHBoxLayout()
        device_buttons.setSpacing(8)
        self.btn_refresh = QPushButton("Refresh")
        self.btn_refresh.clicked.connect(self._enumerate_hid_devices)
        device_buttons.addWidget(self.btn_refresh)

        self.btn_toggle = QPushButton("Start")
        self.btn_toggle.setObjectName("primaryButton")
        self.btn_toggle.clicked.connect(self._toggle_reading)
        device_buttons.addWidget(self.btn_toggle)
        device_layout.addLayout(device_buttons)

        left_layout.addWidget(device_box)

        gate_box = QGroupBox()
        gate_box.setObjectName("card")
        gate_layout_root = QVBoxLayout(gate_box)
        gate_layout_root.setSpacing(10)
        gate_layout_root.addWidget(self._make_card_title("Gate Time"))
        gate_layout = QHBoxLayout()
        gate_layout.setSpacing(8)

        gate_specs = [
            ("0.1s", 0, "g0.1"),
            ("1s", 1, "g1"),
            ("10s", 2, "g10"),
        ]

        for text, gate_index, command in gate_specs:
            button = QPushButton(text)
            button.setCheckable(True)
            button.setProperty("role", "gate")
            button.clicked.connect(
                lambda _checked=False, idx=gate_index, cmd=command: self._send_gate_command(idx, cmd)
            )
            self.gate_buttons[gate_index] = button
            gate_layout.addWidget(button)
        gate_layout_root.addLayout(gate_layout)

        left_layout.addWidget(gate_box)

        stats_box = QGroupBox()
        stats_box.setObjectName("card")
        stats_layout = QVBoxLayout(stats_box)
        stats_layout.setSpacing(8)
        stats_layout.addWidget(self._make_card_title("Statistics"))

        stats_layout.addWidget(QLabel("Frequency"))
        self.lbl_stat_frequency = QLabel("-- Hz")
        self.lbl_stat_frequency.setObjectName("statValue")
        stats_layout.addWidget(self.lbl_stat_frequency)

        stats_layout.addWidget(QLabel("Gate Period"))
        self.lbl_stat_gate = QLabel("--")
        self.lbl_stat_gate.setObjectName("statValue")
        stats_layout.addWidget(self.lbl_stat_gate)

        stats_layout.addWidget(QLabel("Frame Count"))
        self.lbl_stat_frames = QLabel("0")
        self.lbl_stat_frames.setObjectName("statValue")
        stats_layout.addWidget(self.lbl_stat_frames)

        left_layout.addWidget(stats_box)

        log_box = QGroupBox()
        log_box.setObjectName("card")
        log_layout = QVBoxLayout(log_box)
        log_layout.setSpacing(8)

        log_header = QHBoxLayout()
        log_title = self._make_card_title("Data Payload (ASCII)")
        log_header.addWidget(log_title)
        log_header.addStretch(1)
        self.btn_clear_log = QPushButton("Clear")
        self.btn_clear_log.setObjectName("ghostButton")
        self.btn_clear_log.clicked.connect(lambda: self.text_console.clear())
        log_header.addWidget(self.btn_clear_log)
        log_layout.addLayout(log_header)

        self.text_console = QTextEdit()
        self.text_console.setObjectName("payloadConsole")
        self.text_console.setReadOnly(True)
        self.text_console.setMinimumHeight(120)
        self.text_console.setMaximumHeight(150)
        log_layout.addWidget(self.text_console)
        left_layout.addWidget(log_box)
        left_layout.addStretch(1)

        plot_box = QGroupBox()
        plot_box.setObjectName("card")
        plot_layout = QVBoxLayout(plot_box)
        plot_layout.setContentsMargins(10, 8, 10, 10)
        plot_layout.setSpacing(6)
        plot_layout.addWidget(self._make_card_title("Frequency Plotter"))
        self.plot_widget = FrequencyPlotWidget(max_points=6000)
        self.plot_widget.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)
        plot_layout.addWidget(self.plot_widget, 1)

        axis_controls = QFrame()
        axis_controls.setObjectName("axisControls")
        axis_layout = QVBoxLayout(axis_controls)
        axis_layout.setContentsMargins(0, 0, 0, 0)
        axis_layout.setSpacing(6)

        axis_header = QHBoxLayout()
        lbl_axis_title = QLabel("Axis Controls")
        lbl_axis_title.setObjectName("axisControlsTitle")
        axis_header.addWidget(lbl_axis_title)
        axis_header.addStretch(1)
        self.btn_axis_mode = QPushButton("Auto Mode")
        self.btn_axis_mode.setObjectName("axisModeButton")
        self.btn_axis_mode.setCheckable(True)
        self.btn_axis_mode.clicked.connect(self._toggle_axis_mode)
        axis_header.addWidget(self.btn_axis_mode)
        axis_layout.addLayout(axis_header)

        axis_layout.addWidget(self._build_axis_slider_row(
            "X-Axis Width (seconds)", "lbl_x_axis", "slider_x_axis", 10, 100, 20
        ))
        axis_layout.addWidget(self._build_axis_slider_row(
            "Y-Scale (Hz/div)", "lbl_y_axis_scale", "slider_y_axis_scale", 0, 100, 38
        ))

        self.slider_x_axis.valueChanged.connect(self._on_x_axis_slider_changed)
        self.slider_y_axis_scale.valueChanged.connect(self._on_y_axis_scale_changed)
        self._on_x_axis_slider_changed(self.slider_x_axis.value())
        self._on_y_axis_scale_changed(self.slider_y_axis_scale.value())
        self._set_axis_mode(True)

        plot_layout.addWidget(axis_controls)
        right_layout.addWidget(plot_box, 1)

    @staticmethod
    def _make_card_title(text: str) -> QLabel:
        title = QLabel(text)
        title.setObjectName("cardTitle")
        return title

    @staticmethod
    def _create_axis_slider(minimum: int, maximum: int, value: int) -> QSlider:
        slider = QSlider(Qt.Orientation.Horizontal)
        slider.setRange(minimum, maximum)
        slider.setValue(value)
        slider.setSingleStep(1)
        slider.setPageStep(max(1, (maximum - minimum) // 20))
        return slider

    def _build_axis_slider_row(
        self,
        title: str,
        label_attr: str,
        slider_attr: str,
        minimum: int,
        maximum: int,
        value: int,
    ) -> QWidget:
        row_widget = QWidget()
        row_layout = QVBoxLayout(row_widget)
        row_layout.setContentsMargins(0, 0, 0, 0)
        row_layout.setSpacing(4)

        header_layout = QHBoxLayout()
        header_layout.setContentsMargins(0, 0, 0, 0)
        header_layout.setSpacing(6)
        header_layout.addWidget(QLabel(title))
        header_layout.addStretch(1)
        value_label = QLabel(str(value))
        value_label.setObjectName("axisValue")
        header_layout.addWidget(value_label)
        row_layout.addLayout(header_layout)

        slider = self._create_axis_slider(minimum, maximum, value)
        row_layout.addWidget(slider)

        setattr(self, label_attr, value_label)
        setattr(self, slider_attr, slider)
        return row_widget

    def _apply_theme(self):
        self.setStyleSheet(
            """
            QMainWindow {
                background: #F2F5FA;
                color: #25354D;
                font-family: "Avenir Next", "Segoe UI", sans-serif;
            }
            QLabel {
                color: #526884;
                font-size: 11px;
            }
            QFrame#headerCard {
                background: #FFFFFF;
                border: 1px solid #D8E1EC;
                border-radius: 10px;
            }
            QLabel#headerTitle {
                color: #1E2E47;
                font-size: 22px;
                font-weight: 700;
            }
            QLabel#headerSubtitle {
                color: #6D82A0;
                font-size: 12px;
                font-weight: 500;
            }
            QFrame#statusDot {
                border-radius: 4px;
            }
            QLabel#statusLabel {
                color: #5D7391;
                font-size: 12px;
                font-weight: 600;
            }
            QLabel#cardTitle {
                color: #2D3F5C;
                font-size: 12px;
                font-weight: 700;
            }
            QGroupBox#card {
                background: #FFFFFF;
                border: 1px solid #D8E1EC;
                border-radius: 10px;
                margin-top: 0px;
                padding-top: 0px;
            }
            QComboBox {
                background: #F8FAFE;
                border: 1px solid #C9D5E6;
                border-radius: 8px;
                min-height: 20px;
                padding: 6px 9px;
                color: #324A68;
                font-size: 11px;
                combobox-popup: 0;
            }
            QComboBox::drop-down {
                border: none;
                width: 20px;
            }
            QComboBox QAbstractItemView {
                background: #F8FAFE;
                color: #324A68;
                border: 1px solid #C9D5E6;
                selection-background-color: #DCE8FF;
                selection-color: #1F3553;
                font-size: 11px;
                outline: 0px;
            }
            QComboBox QAbstractItemView::item {
                min-height: 22px;
                padding: 2px 8px;
            }
            QFrame#axisControls {
                border-top: 1px solid #E1E8F2;
                margin-top: 2px;
                padding-top: 6px;
            }
            QLabel#axisControlsTitle {
                color: #3A4E6C;
                font-size: 11px;
                font-weight: 700;
            }
            QLabel#axisValue {
                color: #405573;
                font-size: 10px;
                font-weight: 600;
            }
            QSlider::groove:horizontal {
                border: 1px solid #C9D5E6;
                height: 4px;
                background: #EDF2FA;
                border-radius: 2px;
            }
            QSlider::handle:horizontal {
                background: #2E73FA;
                border: 1px solid #235CD4;
                width: 10px;
                margin: -5px 0;
                border-radius: 5px;
            }
            QPushButton {
                background: #E9EEF6;
                border: 1px solid #DCE4F0;
                border-radius: 10px;
                min-height: 26px;
                padding: 6px 12px;
                color: #385172;
                font-size: 11px;
                font-weight: 600;
            }
            QPushButton:hover {
                background: #E1E9F4;
            }
            QPushButton:pressed {
                background: #D5E1F0;
            }
            QPushButton:disabled {
                background: #EEF3F9;
                border-color: #E2E9F3;
                color: #8FA2B8;
            }
            QPushButton#primaryButton {
                background: #2861E3;
                border: 1px solid #2256CB;
                color: #FFFFFF;
            }
            QPushButton#primaryButton:hover {
                background: #2559D1;
            }
            QPushButton#primaryButton:pressed {
                background: #204DAD;
            }
            QPushButton#ghostButton {
                min-height: 18px;
                padding: 3px 10px;
                font-size: 10px;
            }
            QPushButton#axisModeButton {
                min-height: 20px;
                padding: 4px 10px;
                font-size: 10px;
                border-radius: 8px;
            }
            QPushButton#axisModeButton:checked {
                background: #2BA95E;
                border-color: #259451;
                color: #FFFFFF;
            }
            QPushButton[role="gate"]:checked {
                background: #2861E3;
                border-color: #2256CB;
                color: #FFFFFF;
            }
            QLabel#statValue {
                color: #1E2E47;
                font-size: 18px;
                font-weight: 700;
            }
            QTextEdit#payloadConsole {
                background: #071736;
                border: 1px solid #0D2D5A;
                border-radius: 12px;
                color: #8FA2BE;
                padding: 10px;
                font-family: "JetBrains Mono", "Menlo", "Consolas", monospace;
                font-size: 11px;
            }
            """
        )

    def _set_axis_mode(self, auto_axis: bool):
        self.btn_axis_mode.blockSignals(True)
        self.btn_axis_mode.setChecked(auto_axis)
        self.btn_axis_mode.setText("Auto Mode" if auto_axis else "Manual Mode")
        self.btn_axis_mode.blockSignals(False)

        self.slider_y_axis_scale.setEnabled(not auto_axis)
        self.plot_widget.set_axis_auto(auto_axis)

        if not auto_axis:
            self._apply_manual_axis_to_plot()

    def _toggle_axis_mode(self, checked: bool):
        self._set_axis_mode(bool(checked))

    def _on_x_axis_slider_changed(self, value: int):
        self.plot_widget.set_window_seconds(float(value))
        self.lbl_x_axis.setText(f"{value} s")

    @staticmethod
    def _axis_scale_from_slider(value: int) -> float:
        ratio = max(0.0, min(1.0, value / 100.0))
        min_hz_per_div = 0.5
        max_hz_per_div = 20_000.0
        return min_hz_per_div * ((max_hz_per_div / min_hz_per_div) ** ratio)

    @staticmethod
    def _format_axis_scale(hz_per_div: float) -> str:
        return f"{format_frequency_hz(hz_per_div)}/div"

    def _on_y_axis_scale_changed(self, value: int):
        hz_per_div = self._axis_scale_from_slider(value)
        self.lbl_y_axis_scale.setText(self._format_axis_scale(hz_per_div))

        if self.btn_axis_mode.isChecked():
            self._set_axis_mode(False)
            return

        self.plot_widget.set_manual_hz_per_div(hz_per_div)

    def _apply_manual_axis_to_plot(self):
        self.plot_widget.set_manual_hz_per_div(
            self._axis_scale_from_slider(self.slider_y_axis_scale.value())
        )

    def _set_connection_state(self, connected: bool):
        if connected:
            self.status_dot.setStyleSheet(
                "background: #3BC769; border: 1px solid #33B05D; border-radius: 4px;"
            )
            self.lbl_status.setText("Live")
        else:
            self.status_dot.setStyleSheet(
                "background: #BCC9DA; border: 1px solid #AAB8CC; border-radius: 4px;"
            )
            self.lbl_status.setText("Idle")

    def _fit_to_screen(self):
        screen = self.screen() or QApplication.primaryScreen()
        if screen is None:
            self.resize(1280, 820)
            return

        area = screen.availableGeometry()
        available_width = max(320, area.width() - 36)
        available_height = max(320, area.height() - 36)
        width = min(1440, available_width)
        height = min(900, available_height)
        x_pos = area.x() + (area.width() - width) // 2
        y_pos = area.y() + (area.height() - height) // 2
        self.setGeometry(x_pos, y_pos, width, height)

    def _set_command_controls_enabled(self, enabled: bool):
        for button in self.gate_buttons.values():
            button.setEnabled(enabled)

    def _reset_dashboard_state(self):
        self._frame_count = 0
        self._plot_base_tick_ms = None
        self._plot_last_tick_ms = None
        self._plot_wall_start = None
        self.lbl_stat_frequency.setText(format_frequency_hz(0.0))
        self.lbl_stat_gate.setText("1 s")
        self.lbl_stat_frames.setText("0")
        self._set_gate_button_state(1)
        self.plot_widget.clear()

    def _enumerate_hid_devices(self):
        self.combo_devices.clear()

        try:
            enumerated_devices = hid.enumerate()

            for index, device in enumerate(enumerated_devices):
                path = device.get("path")
                if not path:
                    continue

                vid = device.get("vendor_id", 0)
                pid = device.get("product_id", 0)
                manufacturer = device.get("manufacturer_string", "Unknown")
                product = device.get("product_string", "Unknown")
                display = f"[{vid:04X}:{pid:04X}] {manufacturer} {product}"

                if self.combo_devices.findText(display) >= 0:
                    display = f"{display} ({index + 1})"

                self.combo_devices.addItem(display, path)

            if self.combo_devices.count() > 0:
                self._append_log(
                    f"System enumeration completed. Found {self.combo_devices.count()} endpoints."
                )
            else:
                self._append_log("System enumeration completed. No HID endpoints detected.")

        except Exception as exc:
            QMessageBox.critical(self, "Enumeration Failure", f"Failed to enumerate USB devices:\n{exc}")

    def _toggle_reading(self):
        if self.reader_thread is None or not self.reader_thread.isRunning():
            self._start_reading()
        else:
            self._stop_reading()

    def _start_reading(self):
        selected_index = self.combo_devices.currentIndex()
        if selected_index < 0:
            QMessageBox.warning(self, "Selection Error", "Please select a valid HID device.")
            return

        device_path = self.combo_devices.currentData()
        if not device_path:
            QMessageBox.warning(self, "Selection Error", "Selected device has no valid HID path.")
            return

        self.reader_thread = HIDReaderThread(device_path)
        self.reader_thread.data_received.connect(self._append_log)
        self.reader_thread.sample_received.connect(self._update_live_sample)
        self.reader_thread.error_occurred.connect(self._handle_thread_error)
        self.reader_thread.start()

        self.btn_toggle.setText("Stop")
        self.combo_devices.setEnabled(False)
        self.btn_refresh.setEnabled(False)
        self._set_command_controls_enabled(True)
        self._set_connection_state(True)
        self._reset_dashboard_state()

        self._append_log("--- Connection established. Monitoring ASCII stream. ---")
        self._send_command("stream on", log_tx=False)
        self._send_command("status", log_tx=False)

    def _stop_reading(self):
        if self.reader_thread and self.reader_thread.isRunning():
            self.reader_thread.stop_reading()
            self.reader_thread = None

        self.btn_toggle.setText("Start")
        self.combo_devices.setEnabled(True)
        self.btn_refresh.setEnabled(True)
        self._set_command_controls_enabled(False)
        self._set_connection_state(False)
        self._append_log("--- Connection terminated. ---")

    def _handle_thread_error(self, error_message: str):
        self._append_log(f"ERROR: {error_message}")
        self._stop_reading()

    def _send_command(self, command: str, log_tx: bool = True) -> bool:
        if self.reader_thread is None or not self.reader_thread.isRunning():
            self._append_log("[TX] Reader not running. Start reading first.")
            return False

        self.reader_thread.enqueue_command(command)
        if log_tx:
            self._append_log(f"[TX] {command}")
        return True

    def _send_gate_command(self, gate_index: int, command: str):
        if self._send_command(command):
            self._set_gate_button_state(gate_index)
            gate_map = {0: "0.1 s", 1: "1 s", 2: "10 s"}
            self.lbl_stat_gate.setText(gate_map.get(gate_index, "--"))

    def _set_gate_button_state(self, gate_index):
        for index, button in self.gate_buttons.items():
            button.setChecked(gate_index == index)

    def _update_live_sample(self, sample: dict):
        freq_hz = float(sample.get("freq_hz", 0.0))
        gate_label = format_gate_label(sample.get("gate_label", "--"))

        self._frame_count += 1
        self.lbl_stat_frequency.setText(format_frequency_hz(freq_hz))
        self.lbl_stat_gate.setText(gate_label)
        self.lbl_stat_frames.setText(str(self._frame_count))

        gate_index = sample.get("gate_index")
        if isinstance(gate_index, int):
            self._set_gate_button_state(gate_index)

        tick_ms = sample.get("tick_ms")
        if isinstance(tick_ms, int):
            if self._plot_last_tick_ms is not None and tick_ms < self._plot_last_tick_ms:
                self._plot_base_tick_ms = tick_ms
                self._plot_wall_start = datetime.now()
                self.plot_widget.clear()

            if self._plot_base_tick_ms is None:
                self._plot_base_tick_ms = tick_ms
                self._plot_wall_start = datetime.now()

            self._plot_last_tick_ms = tick_ms
            elapsed_s = max(0.0, (tick_ms - self._plot_base_tick_ms) / 1000.0)
        else:
            if self._plot_wall_start is None:
                self._plot_wall_start = datetime.now()
            elapsed_s = (
                max(0.0, self.plot_widget.last_time() - self._plot_wall_start.timestamp()) + 0.1
            )

        timestamp_s = self._plot_wall_start.timestamp() + elapsed_s
        self.plot_widget.add_point(timestamp_s, freq_hz)

    def _append_log(self, message: str):
        self.text_console.append(message)
        scrollbar = self.text_console.verticalScrollBar()
        scrollbar.setValue(scrollbar.maximum())

    def closeEvent(self, event):
        if self.reader_thread and self.reader_thread.isRunning():
            self.reader_thread.stop_reading()
        event.accept()


if __name__ == "__main__":
    app = QApplication(sys.argv)
    window = HIDMonitorWindow()
    window.show()
    sys.exit(app.exec())
