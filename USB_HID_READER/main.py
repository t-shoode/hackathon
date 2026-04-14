import sys
import queue
from datetime import datetime
import hid
from PyQt6.QtWidgets import (
    QApplication,
    QMainWindow,
    QWidget,
    QVBoxLayout,
    QHBoxLayout,
    QComboBox,
    QPushButton,
    QLineEdit,
    QTextEdit,
    QLabel,
    QMessageBox,
)
from PyQt6.QtCore import QThread, pyqtSignal


class HIDReaderThread(QThread):
    """
    Ізольований робочий потік для неблокуючого зчитування даних.
    Модифіковано для десеріалізації ASCII-пакетів із 64-байтових HID-звітів.
    """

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
    def _try_parse_sample(decoded_line: str):
        if not decoded_line.startswith("@"):
            return None

        parts = decoded_line.split(",")
        if len(parts) != 5:
            return None

        if parts[0] not in ("@S", "@T"):
            return None

        try:
            sample = {
                "tag": parts[0][1],
                "seq": int(parts[1]),
                "tick_ms": int(parts[2]),
                "freq_hz": int(parts[3]),
                "gate_index": int(parts[4]),
            }
        except ValueError:
            return None

        gate_map = {0: "0.1s", 1: "1s", 2: "10s"}
        sample["gate_label"] = gate_map.get(sample["gate_index"], str(sample["gate_index"]))
        return sample

    def run(self):
        """Головний цикл виконання потоку."""
        try:
            self.active_device = hid.device()
            self.active_device.open_path(self.device_path)
            self.active_device.set_nonblocking(1)

            while self.is_running:
                self._flush_pending_commands()

                # Зчитування вектора даних (фіксований розмір транзакції — 64 байти)
                data_payload = self.active_device.read(64)

                if data_payload:
                    # Трансформація списку цілочисельних значень у байтовий масив
                    raw_bytes = bytes(data_payload)

                    # Відсікання кінцевих нульових байтів (padding 0x00)
                    trimmed_bytes = raw_bytes.rstrip(b"\x00")

                    if not trimmed_bytes:
                        continue

                    # Buffer payload and split strictly on CR/LF so packets can be
                    # merged/split without breaking line-based frames.
                    self._rx_buffer.extend(trimmed_bytes)
                    self._rx_buffer = self._rx_buffer.replace(b"\r", b"\n")

                    while True:
                        newline_index = self._rx_buffer.find(b"\n")
                        if newline_index < 0:
                            # Safety reset in case host receives malformed stream without terminator.
                            if len(self._rx_buffer) > 512:
                                self._rx_buffer.clear()
                            break

                        line_bytes = bytes(self._rx_buffer[:newline_index]).strip()
                        del self._rx_buffer[: newline_index + 1]

                        if not line_bytes:
                            continue

                        decoded_text = line_bytes.decode("utf-8", errors="replace")
                        timestamp = datetime.now().strftime("%H:%M:%S.%f")[:-3]
                        formatted_output = f"[{timestamp}] {decoded_text}"
                        self.data_received.emit(formatted_output)

                        sample = self._try_parse_sample(decoded_text)
                        if sample is not None:
                            self.sample_received.emit(sample)
                else:
                    # Системна затримка для мінімізації навантаження на планувальник ОС (10 мс)
                    self.msleep(10)

        except Exception as e:
            self.error_occurred.emit(f"Hardware Exception: {str(e)}")
        finally:
            if self.active_device:
                try:
                    self.active_device.close()
                except Exception:
                    pass

    def enqueue_command(self, command: str):
        """Постановка текстової команди у чергу передачі HID OUT."""
        if command is None:
            return

        cmd = command.strip()
        if not cmd:
            return

        self._tx_queue.put(cmd)

    def _flush_pending_commands(self):
        """Надсилає команди з черги у HID OUT endpoint."""
        if self.active_device is None:
            return

        for _ in range(4):
            try:
                cmd = self._tx_queue.get_nowait()
            except queue.Empty:
                break

            self._write_command(cmd)

    def _write_command(self, command: str):
        payload = (command + "\r\n").encode("ascii", errors="ignore")[:64]

        # HIDAPI часто очікує report-id у першому байті, навіть якщо він 0.
        report_with_id = bytearray(65)
        report_with_id[0] = 0
        report_with_id[1 : 1 + len(payload)] = payload

        try:
            self.active_device.write(report_with_id)
            return
        except Exception:
            pass

        # Fallback для стеків, які приймають голий 64-байтовий OUT report.
        report_no_id = bytearray(64)
        report_no_id[: len(payload)] = payload
        self.active_device.write(report_no_id)

    def stop_reading(self):
        """Процедура безпечного переривання апаратного опитування."""
        self.is_running = False
        self.wait()


class HIDMonitorWindow(QMainWindow):
    """
    Головне вікно графічного застосунку (PyQt6).
    """

    def __init__(self):
        super().__init__()
        self.setWindowTitle("USB HID Read-Only Monitor (ASCII Decoder)")
        self.resize(850, 550)

        self.device_mapping = {}
        self.reader_thread = None

        self._construct_ui()
        self._enumerate_hid_devices()

    def _construct_ui(self):
        """Ініціалізація та просторове компонування елементів інтерфейсу."""
        central_widget = QWidget()
        self.setCentralWidget(central_widget)

        main_layout = QVBoxLayout(central_widget)

        # Консоль керування
        control_layout = QHBoxLayout()

        label = QLabel("Target HID Device:")
        control_layout.addWidget(label)

        self.combo_devices = QComboBox()
        self.combo_devices.setSizeAdjustPolicy(
            QComboBox.SizeAdjustPolicy.AdjustToContents
        )
        control_layout.addWidget(self.combo_devices, stretch=1)

        self.btn_refresh = QPushButton("Refresh List")
        self.btn_refresh.clicked.connect(self._enumerate_hid_devices)
        control_layout.addWidget(self.btn_refresh)

        self.btn_toggle = QPushButton("Start Reading")
        self.btn_toggle.clicked.connect(self._toggle_reading)
        control_layout.addWidget(self.btn_toggle)

        main_layout.addLayout(control_layout)

        tx_layout = QHBoxLayout()
        self.input_command = QLineEdit()
        self.input_command.setPlaceholderText("Enter command (status, mode direct, mode auto, stream on)...")
        self.input_command.returnPressed.connect(self._send_manual_command)
        tx_layout.addWidget(self.input_command, stretch=1)

        self.btn_send = QPushButton("Send")
        self.btn_send.clicked.connect(self._send_manual_command)
        tx_layout.addWidget(self.btn_send)

        self.btn_status = QPushButton("Status")
        self.btn_status.clicked.connect(lambda: self._send_command("status"))
        tx_layout.addWidget(self.btn_status)

        self.btn_mode_direct = QPushButton("Mode Direct")
        self.btn_mode_direct.clicked.connect(lambda: self._send_command("mode direct"))
        tx_layout.addWidget(self.btn_mode_direct)

        self.btn_mode_auto = QPushButton("Mode Auto")
        self.btn_mode_auto.clicked.connect(lambda: self._send_command("mode auto"))
        tx_layout.addWidget(self.btn_mode_auto)

        main_layout.addLayout(tx_layout)

        self.lbl_live = QLabel("Live Frequency: -- Hz (gate --)")
        self.lbl_live.setStyleSheet("font-size: 14px; font-weight: 600;")
        main_layout.addWidget(self.lbl_live)

        # Консоль виведення даних
        log_label = QLabel("Incoming Data Payload (Decoded ASCII):")
        main_layout.addWidget(log_label)

        self.text_console = QTextEdit()
        self.text_console.setReadOnly(True)
        self.text_console.setStyleSheet(
            "font-family: Menlo, Consolas, monospace; font-size: 13px; background-color: #1E1E1E; color: #4AF626;"
        )
        main_layout.addWidget(self.text_console)

    def _enumerate_hid_devices(self):
        """Системна ідентифікація підключених HID-пристроїв."""
        self.combo_devices.clear()
        self.device_mapping.clear()

        try:
            enumerated_devices = hid.enumerate()

            for dev in enumerated_devices:
                vid = dev.get("vendor_id", 0)
                pid = dev.get("product_id", 0)
                manufacturer = dev.get("manufacturer_string", "Unknown")
                product = dev.get("product_string", "Unknown")
                path = dev.get("path")

                display_string = f"[{vid:04X}:{pid:04X}] {manufacturer} - {product}"

                if path:
                    self.device_mapping[display_string] = path
                    self.combo_devices.addItem(display_string)

            if self.combo_devices.count() > 0:
                self._append_log(
                    f"System enumeration completed. Found {self.combo_devices.count()} endpoints."
                )
            else:
                self._append_log(
                    "System enumeration completed. No HID endpoints detected."
                )

        except Exception as e:
            QMessageBox.critical(
                self, "Enumeration Failure", f"Failed to enumerate USB devices:\n{e}"
            )

    def _toggle_reading(self):
        """Тригер автомата станів опитування пристрою."""
        if self.reader_thread is None or not self.reader_thread.isRunning():
            self._start_reading()
        else:
            self._stop_reading()

    def _start_reading(self):
        """Запуск асинхронного читання."""
        selected_text = self.combo_devices.currentText()
        if not selected_text or selected_text not in self.device_mapping:
            QMessageBox.warning(
                self, "Selection Error", "Please select a valid HID device."
            )
            return

        device_path = self.device_mapping[selected_text]

        self.reader_thread = HIDReaderThread(device_path)
        self.reader_thread.data_received.connect(self._append_log)
        self.reader_thread.sample_received.connect(self._update_live_sample)
        self.reader_thread.error_occurred.connect(self._handle_thread_error)
        self.reader_thread.start()

        self.btn_toggle.setText("Stop Reading")
        self.combo_devices.setEnabled(False)
        self.btn_refresh.setEnabled(False)
        self._append_log(
            "\n--- Connection Established. Monitoring decoded ASCII stream... ---"
        )

        self._send_command("stream on", log_tx=False)
        self._send_command("status", log_tx=False)

    def _stop_reading(self):
        """Примусова зупинка асинхронного читання."""
        if self.reader_thread and self.reader_thread.isRunning():
            self.reader_thread.stop_reading()
            self.reader_thread = None

        self.btn_toggle.setText("Start Reading")
        self.combo_devices.setEnabled(True)
        self.btn_refresh.setEnabled(True)
        self._append_log("--- Connection Terminated by System/User. ---")

    def _handle_thread_error(self, error_message: str):
        """Механізм перехоплення фатальних апаратних помилок."""
        self._append_log(f"ERROR: {error_message}")
        self._stop_reading()

    def _send_manual_command(self):
        command = self.input_command.text().strip()
        if not command:
            return

        self._send_command(command)
        self.input_command.clear()

    def _send_command(self, command: str, log_tx: bool = True):
        if self.reader_thread is None or not self.reader_thread.isRunning():
            self._append_log("[TX] Reader not running. Start reading first.")
            return

        self.reader_thread.enqueue_command(command)
        if log_tx:
            self._append_log(f"[TX] {command}")

    def _update_live_sample(self, sample: dict):
        """Оновлення компактної live-індикації за кадрами @S/@T."""
        freq_hz = sample.get("freq_hz", 0)
        gate_label = sample.get("gate_label", "?")
        tag = sample.get("tag", "S")
        self.lbl_live.setText(
            f"Live Frequency: {freq_hz} Hz (gate {gate_label}, frame {tag})"
        )

    def _append_log(self, message: str):
        """Синхронна інтеграція текстових даних у GUI."""
        self.text_console.append(message)
        scrollbar = self.text_console.verticalScrollBar()
        scrollbar.setValue(scrollbar.maximum())

    def closeEvent(self, event):
        """Гарантоване звільнення пам'яті та закриття файлових дескрипторів."""
        if self.reader_thread and self.reader_thread.isRunning():
            self.reader_thread.stop_reading()
        event.accept()


if __name__ == "__main__":
    app = QApplication(sys.argv)
    window = HIDMonitorWindow()
    window.show()
    sys.exit(app.exec())
