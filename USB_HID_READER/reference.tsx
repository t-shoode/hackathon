import { useState, useEffect } from "react";
import { ChevronDown, Activity } from "lucide-react";
import {
  LineChart,
  Line,
  XAxis,
  YAxis,
  CartesianGrid,
  Tooltip,
  ResponsiveContainer,
} from "recharts";

type GateTime = 0.1 | 1 | 10;

interface HIDDevice {
  id: string;
  name: string;
  vendor: string;
}

interface DataPoint {
  time: string;
  frequency: number;
}

export default function App() {
  const [gateTime, setGateTime] = useState<GateTime>(1);
  const [frequency, setFrequency] = useState<number>(0);
  const [frameCount, setFrameCount] = useState<number>(0);
  const [isReading, setIsReading] = useState(false);
  const [selectedDevice, setSelectedDevice] = useState<HIDDevice | null>(null);
  const [isDropdownOpen, setIsDropdownOpen] = useState(false);
  const [dataPayload, setDataPayload] = useState<string[]>([]);
  const [chartData, setChartData] = useState<DataPoint[]>([]);
  const [autoAxis, setAutoAxis] = useState(true);
  const [xAxisPoints, setXAxisPoints] = useState(20);
  const [yAxisMin, setYAxisMin] = useState(6999500);
  const [yAxisMax, setYAxisMax] = useState(7000500);

  // Mock HID devices
  const devices: HIDDevice[] = [
    {
      id: "0483:5750",
      name: "STMicroelectronics STM32 Frequency Counter",
      vendor: "STMicroelectronics",
    },
    { id: "046d:c52b", name: "Logitech USB Receiver", vendor: "Logitech" },
    { id: "05ac:024f", name: "Apple Keyboard", vendor: "Apple Inc." },
  ];

  // Simulate HID port reading
  useEffect(() => {
    if (!isReading || !selectedDevice) return;

    const interval = setInterval(() => {
      const baseFrequency = 7000000;
      const variance = gateTime === 0.1 ? 500 : gateTime === 1 ? 50 : 5;
      const randomOffset = (Math.random() - 0.5) * variance;
      const newFrequency = baseFrequency + randomOffset;

      setFrequency(Number(newFrequency.toFixed(2)));
      setFrameCount((prev) => prev + 1);

      // Update chart data
      const now = new Date();
      const timeStr = `${now.getHours().toString().padStart(2, "0")}:${now.getMinutes().toString().padStart(2, "0")}:${now.getSeconds().toString().padStart(2, "0")}`;
      setChartData((prev) => {
        const newData = [...prev, { time: timeStr, frequency: newFrequency }];
        return newData.slice(-Math.max(xAxisPoints, 20)); // Keep based on xAxisPoints
      });

      // Generate data payload
      const timestamp = now.toTimeString().split(" ")[0];
      const payload = `[${timestamp}] @5,2696,125489,${Math.floor(newFrequency)},1`;
      setDataPayload((prev) => [...prev.slice(-10), payload]);
    }, gateTime * 1000);

    return () => clearInterval(interval);
  }, [gateTime, isReading, selectedDevice]);

  const handleStartReading = () => {
    if (selectedDevice && !isReading) {
      setIsReading(true);
      setDataPayload([]);
      setChartData([]);
      setFrameCount(0);
    }
  };

  const handleStopReading = () => {
    setIsReading(false);
  };

  const handleRefreshList = () => {
    setSelectedDevice(null);
    setIsReading(false);
    setDataPayload([]);
    setChartData([]);
    setFrameCount(0);
    setFrequency(0);
  };

  const handleClearLog = () => {
    setDataPayload([]);
  };

  return (
    <div className="size-full bg-gradient-to-br from-slate-50 to-slate-100 p-6">
      <div className="max-w-7xl mx-auto">
        {/* Header */}
        <div className="bg-white rounded-lg shadow-sm border border-slate-200 p-6 mb-6">
          <div className="flex items-center justify-between">
            <div>
              <h1 className="text-2xl font-semibold text-slate-800">
                HID Frequency Monitor
              </h1>
              <p className="text-sm text-slate-500 mt-1">
                Real-time USB HID frequency measurement
              </p>
            </div>
            <div className="flex items-center gap-2">
              <div
                className={`w-2 h-2 rounded-full ${isReading ? "bg-green-500" : "bg-slate-300"}`}
              ></div>
              <span className="text-sm text-slate-600">
                {isReading ? "Active" : "Idle"}
              </span>
            </div>
          </div>
        </div>

        <div className="grid grid-cols-3 gap-6 mb-6">
          {/* Left Column - Controls */}
          <div className="col-span-1 space-y-6">
            {/* Device Selection */}
            <div className="bg-white rounded-lg shadow-sm border border-slate-200 p-5">
              <h2 className="text-sm font-semibold text-slate-700 mb-4">
                Device Connection
              </h2>

              <div className="space-y-4">
                <div className="relative">
                  <label className="text-xs font-medium text-slate-600 mb-2 block">
                    HID Device
                  </label>
                  <button
                    onClick={() => setIsDropdownOpen(!isDropdownOpen)}
                    className="w-full bg-white border border-slate-300 rounded-lg px-3 py-2.5 text-left flex items-center justify-between text-sm hover:border-slate-400 transition-colors"
                  >
                    <span className="text-slate-700 truncate">
                      {selectedDevice
                        ? `${selectedDevice.name}`
                        : "Select device..."}
                    </span>
                    <ChevronDown className="w-4 h-4 text-slate-400 flex-shrink-0" />
                  </button>

                  {isDropdownOpen && (
                    <div className="absolute z-10 w-full mt-2 bg-white border border-slate-300 rounded-lg shadow-lg overflow-hidden">
                      {devices.map((device) => (
                        <button
                          key={device.id}
                          onClick={() => {
                            setSelectedDevice(device);
                            setIsDropdownOpen(false);
                          }}
                          className="w-full px-3 py-3 text-left text-sm hover:bg-slate-50 text-slate-700 border-b border-slate-100 last:border-b-0 transition-colors"
                        >
                          <div className="font-medium">{device.name}</div>
                          <div className="text-xs text-slate-500 mt-0.5">
                            {device.id}
                          </div>
                        </button>
                      ))}
                    </div>
                  )}
                </div>

                <div className="flex gap-2">
                  <button
                    onClick={handleRefreshList}
                    className="flex-1 px-4 py-2 bg-slate-100 hover:bg-slate-200 text-slate-700 rounded-lg text-sm font-medium transition-colors"
                  >
                    Refresh
                  </button>
                  {!isReading ? (
                    <button
                      onClick={handleStartReading}
                      disabled={!selectedDevice}
                      className="flex-1 px-4 py-2 bg-blue-600 hover:bg-blue-700 disabled:bg-slate-200 disabled:text-slate-400 text-white rounded-lg text-sm font-medium transition-colors"
                    >
                      Start
                    </button>
                  ) : (
                    <button
                      onClick={handleStopReading}
                      className="flex-1 px-4 py-2 bg-red-600 hover:bg-red-700 text-white rounded-lg text-sm font-medium transition-colors"
                    >
                      Stop
                    </button>
                  )}
                </div>
              </div>
            </div>

            {/* Gate Time */}
            <div className="bg-white rounded-lg shadow-sm border border-slate-200 p-5">
              <h2 className="text-sm font-semibold text-slate-700 mb-4">
                Gate Time
              </h2>
              <div className="grid grid-cols-3 gap-2">
                {([0.1, 1, 10] as GateTime[]).map((time) => (
                  <button
                    key={time}
                    onClick={() => setGateTime(time)}
                    className={`py-3 rounded-lg text-sm font-medium transition-all ${
                      gateTime === time
                        ? "bg-blue-600 text-white shadow-md"
                        : "bg-slate-100 text-slate-600 hover:bg-slate-200"
                    }`}
                  >
                    {time}s
                  </button>
                ))}
              </div>
            </div>

            {/* Live Stats */}
            <div className="bg-white rounded-lg shadow-sm border border-slate-200 p-5">
              <h2 className="text-sm font-semibold text-slate-700 mb-4">
                Statistics
              </h2>
              <div className="space-y-3">
                <div>
                  <div className="text-xs text-slate-500 mb-1">Frequency</div>
                  <div className="text-lg font-mono font-semibold text-slate-800">
                    {frequency.toFixed(2)} Hz
                  </div>
                </div>
                <div>
                  <div className="text-xs text-slate-500 mb-1">Gate Period</div>
                  <div className="text-lg font-mono font-semibold text-slate-800">
                    {gateTime} s
                  </div>
                </div>
                <div>
                  <div className="text-xs text-slate-500 mb-1">Frame Count</div>
                  <div className="text-lg font-mono font-semibold text-slate-800">
                    {frameCount}
                  </div>
                </div>
              </div>
            </div>
          </div>

          {/* Right Column - Plotter and Data */}
          <div className="col-span-2 space-y-6">
            {/* Plotter */}
            <div className="bg-white rounded-lg shadow-sm border border-slate-200 p-5">
              <div className="flex items-center justify-between mb-4">
                <h2 className="text-sm font-semibold text-slate-700">
                  Frequency Plotter
                </h2>
                <Activity
                  className={`w-4 h-4 ${isReading ? "text-green-500" : "text-slate-300"}`}
                />
              </div>

              <div className="h-64">
                <ResponsiveContainer width="100%" height="100%">
                  <LineChart data={chartData}>
                    <CartesianGrid strokeDasharray="3 3" stroke="#e2e8f0" />
                    <XAxis
                      dataKey="time"
                      stroke="#64748b"
                      style={{ fontSize: "11px" }}
                      tick={{ fill: "#64748b" }}
                    />
                    <YAxis
                      stroke="#64748b"
                      style={{ fontSize: "11px" }}
                      tick={{ fill: "#64748b" }}
                      domain={
                        autoAxis ? ["auto", "auto"] : [yAxisMin, yAxisMax]
                      }
                    />
                    <Tooltip
                      contentStyle={{
                        backgroundColor: "#1e293b",
                        border: "none",
                        borderRadius: "8px",
                        color: "#fff",
                        fontSize: "12px",
                      }}
                      formatter={(value: number) => [
                        `${value.toFixed(2)} Hz`,
                        "Frequency",
                      ]}
                    />
                    <Line
                      type="monotone"
                      dataKey="frequency"
                      stroke="#3b82f6"
                      strokeWidth={2}
                      dot={false}
                      isAnimationActive={false}
                    />
                  </LineChart>
                </ResponsiveContainer>
              </div>

              {/* Axis Controls */}
              <div className="mt-6 pt-6 border-t border-slate-200">
                <div className="flex items-center justify-between mb-4">
                  <h3 className="text-xs font-semibold text-slate-700">
                    Axis Controls
                  </h3>
                  <button
                    onClick={() => setAutoAxis(!autoAxis)}
                    className={`px-3 py-1.5 rounded-lg text-xs font-medium transition-colors ${
                      autoAxis
                        ? "bg-green-600 text-white"
                        : "bg-slate-100 text-slate-700 hover:bg-slate-200"
                    }`}
                  >
                    {autoAxis ? "Auto Mode" : "Manual Mode"}
                  </button>
                </div>

                <div className="space-y-4">
                  {/* X Axis Control */}
                  <div>
                    <div className="flex items-center justify-between mb-2">
                      <label className="text-xs font-medium text-slate-600">
                        X-Axis Width (data points)
                      </label>
                      <span className="text-xs font-mono text-slate-700">
                        {xAxisPoints}
                      </span>
                    </div>
                    <input
                      type="range"
                      min="10"
                      max="100"
                      step="5"
                      value={xAxisPoints}
                      onChange={(e) => setXAxisPoints(Number(e.target.value))}
                      className="w-full h-2 bg-slate-200 rounded-lg appearance-none cursor-pointer accent-blue-600"
                    />
                  </div>

                  {/* Y Axis Controls */}
                  <div
                    className={`space-y-3 ${autoAxis ? "opacity-50 pointer-events-none" : ""}`}
                  >
                    <div>
                      <div className="flex items-center justify-between mb-2">
                        <label className="text-xs font-medium text-slate-600">
                          Y-Axis Min (Hz)
                        </label>
                        <span className="text-xs font-mono text-slate-700">
                          {yAxisMin.toLocaleString()}
                        </span>
                      </div>
                      <input
                        type="range"
                        min="6990000"
                        max="6999900"
                        step="100"
                        value={yAxisMin}
                        onChange={(e) => setYAxisMin(Number(e.target.value))}
                        disabled={autoAxis}
                        className="w-full h-2 bg-slate-200 rounded-lg appearance-none cursor-pointer accent-blue-600"
                      />
                    </div>

                    <div>
                      <div className="flex items-center justify-between mb-2">
                        <label className="text-xs font-medium text-slate-600">
                          Y-Axis Max (Hz)
                        </label>
                        <span className="text-xs font-mono text-slate-700">
                          {yAxisMax.toLocaleString()}
                        </span>
                      </div>
                      <input
                        type="range"
                        min="7000100"
                        max="7010000"
                        step="100"
                        value={yAxisMax}
                        onChange={(e) => setYAxisMax(Number(e.target.value))}
                        disabled={autoAxis}
                        className="w-full h-2 bg-slate-200 rounded-lg appearance-none cursor-pointer accent-blue-600"
                      />
                    </div>
                  </div>
                </div>
              </div>
            </div>

            {/* Data Payload */}
            <div className="bg-white rounded-lg shadow-sm border border-slate-200 p-5">
              <div className="flex items-center justify-between mb-4">
                <h2 className="text-sm font-semibold text-slate-700">
                  Data Payload (ASCII)
                </h2>
                <button
                  onClick={handleClearLog}
                  className="px-3 py-1 bg-slate-100 hover:bg-slate-200 text-slate-700 rounded text-xs font-medium transition-colors"
                >
                  Clear
                </button>
              </div>

              <div className="bg-slate-900 rounded-lg p-4 font-mono text-xs h-48 overflow-y-auto">
                {dataPayload.length === 0 ? (
                  <div className="text-slate-500">Waiting for data...</div>
                ) : (
                  dataPayload.map((line, index) => (
                    <div key={index} className="text-green-400 leading-relaxed">
                      {line}
                    </div>
                  ))
                )}
              </div>
            </div>
          </div>
        </div>
      </div>
    </div>
  );
}
