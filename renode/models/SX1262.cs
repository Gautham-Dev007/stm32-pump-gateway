using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;
using Antmicro.Renode.Core;
using Antmicro.Renode.Logging;
using Antmicro.Renode.Peripherals.SPI;
using Antmicro.Renode.Time;

namespace Antmicro.Renode.Peripherals.Miscellaneous
{
    public class SX1262 : ISPIPeripheral, IGPIOReceiver
    {
        public SX1262(IMachine machine)
        {
            this.machine = machine;
            Busy = new GPIO();
            DIO1 = new GPIO();
            BusyUs = 300;
            ResetBusyMs = 3.5;
            Reset();
        }

        public GPIO Busy { get; }
        public GPIO DIO1 { get; }
        public double BusyUs { get; set; }
        public double ResetBusyMs { get; set; }

        // chip modes as in the status byte (sx126x.h): 2 STBY_RC, 3 STBY_XOSC, 4 FS, 5 RX, 6 TX; 0 stands for sleep here
        private const int ModeSleep = 0, ModeStbyRc = 2, ModeStbyXosc = 3, ModeFs = 4, ModeRx = 5, ModeTx = 6;
        private const ushort IrqTxDone = 1 << 0, IrqRxDone = 1 << 1, IrqCrcErr = 1 << 6, IrqTimeout = 1 << 9;
        private const double XtalHz = 32000000.0;

        private double Now => machine.LocalTimeSource.ElapsedVirtualTime.TotalMilliseconds;

        // ------------------------------------------------------------------ pins

        public void OnGPIO(int number, bool value)
        {
            if(number == 0)
            {
                if(!value && !nssLow)
                {
                    nssLow = true;
                    frameIdx = 0;
                    parms.Clear();
                    if(mode == ModeSleep)
                    {
                        mode = ModeStbyRc;          // NSS low wakes the chip from sleep
                        SetBusyFor(1000);
                    }
                    else if(Busy.IsSet)
                    {
                        busyViolations++;
                        this.Log(LogLevel.Warning, "NSS fell while BUSY is high");
                    }
                }
                else if(value && nssLow)
                {
                    nssLow = false;
                    EndOfFrame();
                }
            }
            else if(number == 1)
            {
                var wasLow = !nreset;
                nreset = value;
                if(value && wasLow)
                {
                    resets++;
                    ResetChip();
                    SetBusyFor(ResetBusyMs * 1000.0);
                }
            }
        }

        public void Reset()
        {
            nssLow = false;
            nreset = true;
            frameIdx = 0;
            busyViolations = unknownOps = paramErrors = modeViolations = 0;
            resets = 0;
            late = missed = mismatch = rxCount = txCount = injected = 0;
            txLog.Clear();
            ResetChip();
        }

        private void ResetChip()
        {
            gen++;                                   // cancels every scheduled action of the previous life
            mode = ModeStbyRc;
            packetType = 0;
            rfFreqSteps = 0;
            sf = 7; bwCode = 4; cr = 1; ldro = 0;
            preamble = 8; headerImplicit = false; payloadLen = 0; crcOn = true; invertIq = false;
            txPower = 0; rampTime = 0;
            txBase = 0; rxBase = 0;
            irqMask = 0; irqStatus = 0; dio1Mask = 0;
            rxPayloadLen = 0; rxStart = 0;
            pktRssi = 0; pktSnr = 0;
            lastCmdStatus = 0;
            receiving = false;
            Array.Clear(buffer, 0, buffer.Length);
            regs.Clear();
            devErrors = 0;
            UpdateDio1();
        }

        // ------------------------------------------------------------------ SPI

        public void FinishTransmission() { }

        public byte Transmit(byte data)
        {
            if(!nssLow)
            {
                this.Log(LogLevel.Warning, "SPI byte while NSS is high (0x{0:X2})", data);
                return 0;
            }
            byte miso = 0;
            if(frameIdx == 0)
            {
                opcode = data;
                miso = 0;
                BeginCommand();
            }
            else
            {
                miso = ByteOfFrame(data, frameIdx);
            }
            frameIdx++;
            return miso;
        }

        private byte Status() => (byte)((mode << 4) | (lastCmdStatus << 1));

        // Read-type commands answer from a prepared array: index in the frame where the data starts.
        private byte[] readData = new byte[0];
        private int dataIdx, statusIdx;

        private void BeginCommand()
        {
            readData = new byte[0];
            dataIdx = statusIdx = -1;
            switch(opcode)
            {
            case 0xC0: dataIdx = 1; readData = new byte[] { 0 }; break;                          // GetStatus: the status byte itself
            case 0x12: statusIdx = 1; dataIdx = 2; readData = new byte[] { (byte)(irqStatus >> 8), (byte)irqStatus }; break;
            case 0x13: statusIdx = 1; dataIdx = 2; readData = new byte[] { (byte)rxPayloadLen, (byte)rxStart }; break;
            case 0x14: statusIdx = 1; dataIdx = 2; readData = new byte[] { RssiByte(pktRssi), SnrByte(pktSnr), RssiByte(pktRssi) }; break;
            case 0x15: statusIdx = 1; dataIdx = 2; readData = new byte[] { RssiByte(-100) }; break;
            case 0x11: statusIdx = 1; dataIdx = 2; readData = new byte[] { packetType }; break;
            case 0x17: statusIdx = 1; dataIdx = 2; readData = new byte[] { (byte)(devErrors >> 8), (byte)devErrors }; break;
            case 0x10: statusIdx = 1; dataIdx = 2; readData = new byte[6]; break;
            case 0x1D: break;   // ReadRegister: prepared when the address is complete
            case 0x1E: break;   // ReadBuffer
            }
            if(!KnownOpcode(opcode))
            {
                unknownOps++;
                lastCmdStatus = 4;      // CMD_PROCESS_ERROR (sx126x.h)
                this.Log(LogLevel.Warning, "unknown opcode 0x{0:X2}", opcode);
            }
        }

        private static bool KnownOpcode(byte o)
        {
            switch(o)
            {
            case 0x80: case 0x84: case 0xC1: case 0x83: case 0x82: case 0x9F: case 0x94: case 0xC5:
            case 0x96: case 0x89: case 0x98: case 0x95: case 0x93:
            case 0x0D: case 0x1D: case 0x0E: case 0x1E:
            case 0x08: case 0x12: case 0x02: case 0x9D: case 0x97:
            case 0x86: case 0x8A: case 0x11: case 0x8E: case 0x8B: case 0x8C: case 0x8F: case 0xA0:
            case 0xC0: case 0x13: case 0x14: case 0x15: case 0x10: case 0x00: case 0x17: case 0x07:
                return true;
            }
            return false;
        }

        private byte ByteOfFrame(byte mosi, int idx)
        {
            // write-type commands: the parameter bytes are collected, the command runs at the end of the frame
            switch(opcode)
            {
            case 0x0D: // WriteRegister: addr hi, addr lo, data...
                parms.Add(mosi);
                if(idx >= 3)
                {
                    var addr = (parms[0] << 8) | parms[1];
                    regs[addr + (idx - 3)] = mosi;
                }
                return Status_();
            case 0x0E: // WriteBuffer: offset, data...
                parms.Add(mosi);
                if(idx >= 2)
                {
                    buffer[(parms[0] + (idx - 2)) & 0xFF] = mosi;
                }
                return Status_();
            case 0x1D: // ReadRegister: addr hi, addr lo, NOP, data...
                if(idx == 1 || idx == 2)
                {
                    parms.Add(mosi);
                    return Status_();
                }
                if(idx == 3)
                {
                    return Status_();
                }
                {
                    var addr = (parms[0] << 8) | parms[1];
                    byte v;
                    regs.TryGetValue(addr + (idx - 4), out v);
                    return v;
                }
            case 0x1E: // ReadBuffer: offset, NOP, data...
                if(idx == 1)
                {
                    parms.Add(mosi);
                    return Status_();
                }
                if(idx == 2)
                {
                    return Status_();
                }
                return buffer[(parms[0] + (idx - 3)) & 0xFF];
            }
            if(dataIdx >= 0)
            {
                if(idx == statusIdx)
                {
                    return Status_();
                }
                if(idx >= dataIdx)
                {
                    var k = idx - dataIdx;
                    if(opcode == 0xC0)
                    {
                        return Status_();
                    }
                    return k < readData.Length ? readData[k] : (byte)0;
                }
                return Status_();
            }
            parms.Add(mosi);
            return Status_();
        }

        private byte Status_() => Status();

        private static byte RssiByte(double dbm)
        {
            var v = (int)Math.Round(-dbm * 2.0);     // sx126x.c: rssi_dbm = -byte / 2
            return (byte)Math.Max(0, Math.Min(255, v));
        }

        private static byte SnrByte(double db)
        {
            var v = (int)Math.Round(db * 4.0);       // sx126x.c: snr_db = int8(byte) / 4
            return unchecked((byte)(sbyte)Math.Max(-128, Math.Min(127, v)));
        }

        // ------------------------------------------------------------------ commands (at the end of the frame)

        private void EndOfFrame()
        {
            var frame = frameIdx;
            if(frame == 0)
            {
                return;
            }
            lastCmdStatus = (byte)(KnownOpcode(opcode) ? 0 : 4);
            var p = parms;
            bool need(int n)
            {
                if(p.Count < n)
                {
                    paramErrors++;
                    lastCmdStatus = 4;
                    this.Log(LogLevel.Warning, "opcode 0x{0:X2} with {1} parameter bytes, needs {2}", opcode, p.Count, n);
                    return false;
                }
                return true;
            }
            switch(opcode)
            {
            case 0x80: // SetStandby
                if(need(1)) { CancelRadio(); mode = p[0] == 0 ? ModeStbyRc : ModeStbyXosc; }
                break;
            case 0x84: // SetSleep
                if(need(1)) { CancelRadio(); mode = ModeSleep; }
                break;
            case 0xC1: // SetFs
                CancelRadio(); mode = ModeFs;
                break;
            case 0x8A: // SetPacketType
                if(need(1)) { StdbyOnly("SetPacketType"); packetType = p[0]; }
                break;
            case 0x86: // SetRfFrequency
                if(need(4)) { StdbyOnly("SetRfFrequency"); rfFreqSteps = ((uint)p[0] << 24) | ((uint)p[1] << 16) | ((uint)p[2] << 8) | p[3]; }
                break;
            case 0x8B: // SetModulationParams (LoRa: sf, bw, cr, ldro)
                if(need(4)) { StdbyOnly("SetModulationParams"); sf = p[0]; bwCode = p[1]; cr = p[2]; ldro = p[3]; }
                break;
            case 0x8C: // SetPacketParams (LoRa: preamble hi, lo, header type, payload length, crc, invert iq)
                if(need(6)) { StdbyOnly("SetPacketParams"); preamble = (p[0] << 8) | p[1]; headerImplicit = p[2] != 0; payloadLen = p[3]; crcOn = p[4] != 0; invertIq = p[5] != 0; }
                break;
            case 0x8E: // SetTxParams
                if(need(2)) { txPower = unchecked((sbyte)p[0]); rampTime = p[1]; }
                break;
            case 0x8F: // SetBufferBaseAddress
                if(need(2)) { txBase = p[0]; rxBase = p[1]; }
                break;
            case 0x08: // SetDioIrqParams
                if(need(8)) { irqMask = (ushort)((p[0] << 8) | p[1]); dio1Mask = (ushort)((p[2] << 8) | p[3]); UpdateDio1(); }
                break;
            case 0x02: // ClearIrqStatus
                if(need(2)) { irqStatus &= (ushort)~((p[0] << 8) | p[1]); UpdateDio1(); }
                break;
            case 0x07: // ClearDeviceErrors
                devErrors = 0;
                break;
            case 0x83: // SetTx
                if(need(3)) { StartTx(); }
                break;
            case 0x82: // SetRx
                if(need(3)) { StartRx(((uint)p[0] << 16) | ((uint)p[1] << 8) | p[2]); }
                break;
            case 0x89: need(1); break;                   // Calibrate
            case 0x98: need(2); break;                   // CalibrateImage
            case 0x95: need(4); break;                   // SetPaConfig
            case 0x96: need(1); break;                   // SetRegulatorMode
            case 0x9D: need(1); break;                   // SetDio2AsRfSwitchCtrl
            case 0x97: need(4); break;                   // SetDio3AsTcxoCtrl
            case 0x93: need(1); break;                   // SetRxTxFallbackMode
            case 0xA0: need(1); break;                   // SetLoRaSymbNumTimeout
            }
            if(opcode != 0xC0 && opcode != 0x12 && opcode != 0x13 && opcode != 0x14 && opcode != 0x15 && opcode != 0x11 && opcode != 0x17)
            {
                SetBusyFor(BusyUs);
            }
            parms.Clear();
        }

        private void StdbyOnly(string what)
        {
            if(mode != ModeStbyRc && mode != ModeStbyXosc && mode != ModeFs)
            {
                modeViolations++;
                this.Log(LogLevel.Warning, "{0} while not in standby (mode {1})", what, mode);
            }
        }

        private void CancelRadio()
        {
            gen++;
            receiving = false;
        }

        // ------------------------------------------------------------------ time on air (sx126x.c, v2.3.2)

        private static double BwHz(int code)
        {
            switch(code)
            {
            case 6: return 500000; case 5: return 250000; case 4: return 125000; case 3: return 62500;
            case 10: return 41670; case 2: return 31250; case 9: return 20830; case 1: return 15630;
            case 8: return 10420; case 0: return 7810;
            }
            return 125000;
        }

        // LoRa packet time in ms for a payload of n bytes with the current modulation and packet parameters
        private double AirtimeMs(int n)
        {
            int pld = n;
            bool fix = headerImplicit;
            int crd = cr + 4;
            int ceilNum = (pld << 3) + (crcOn ? 16 : 0) - (4 * sf) + (fix ? 0 : 20);
            int ceilDen;
            if(sf <= 6)
            {
                ceilDen = 4 * sf;
            }
            else
            {
                ceilNum += 8;
                ceilDen = (ldro != 0) ? 4 * (sf - 2) : 4 * sf;
            }
            if(ceilNum < 0)
            {
                ceilNum = 0;
            }
            int intermed = ((ceilNum + ceilDen - 1) / ceilDen) * crd + preamble + 12;
            if(sf <= 6)
            {
                intermed += 2;
            }
            long numerator = (long)(4 * intermed + 1) * (1L << (sf - 2));
            return 1000.0 * numerator / BwHz(bwCode);
        }

        // ------------------------------------------------------------------ TX and RX

        private void Schedule(double ms, Action action)
        {
            var g = gen;
            machine.ScheduleAction(TimeInterval.FromMicroseconds((ulong)Math.Max(1.0, ms * 1000.0)), _ =>
            {
                if(g == gen)
                {
                    action();
                }
            });
        }

        private void StartTx()
        {
            if(packetType != 1)
            {
                devErrors |= 1 << 8;
                this.Log(LogLevel.Warning, "SetTx with packet type {0} (not LoRa)", packetType);
                return;
            }
            CancelRadio();
            mode = ModeTx;
            var n = payloadLen;
            var data = new byte[n];
            for(var i = 0; i < n; i++)
            {
                data[i] = buffer[(txBase + i) & 0xFF];
            }
            var start = Now;
            var air = AirtimeMs(n);
            var end = start + air;
            var hex = new StringBuilder();
            foreach(var b in data)
            {
                hex.Append(b.ToString("x2"));
            }
            txCount++;
            txLog.Append(string.Format(CultureInfo.InvariantCulture, "{0:F3} {1:F3} {2} {3} {4} {5} {6} {7}\n", start, end, FreqHz(), sf, (int)BwHz(bwCode), cr, txPower, hex));
            var sent = data;
            Schedule(air, () =>
            {
                mode = ModeStbyRc;                  // the fallback mode after TX is STDBY_RC
                Raise(IrqTxDone);
                NodesOnFrame(sent);
            });
        }

        private void StartRx(uint timeoutSteps)
        {
            CancelRadio();
            mode = ModeRx;
            rxContinuous = timeoutSteps == 0xFFFFFF;
            if(timeoutSteps != 0 && timeoutSteps != 0xFFFFFF)
            {
                var ms = timeoutSteps * 15.625 / 1000.0;     // one step is 15.625 us
                Schedule(ms, () =>
                {
                    if(mode == ModeRx && !receiving)
                    {
                        mode = ModeStbyRc;
                        Raise(IrqTimeout);
                    }
                });
            }
        }

        // a packet from the air (called from the monitor)
        public void Inject(string hex, int rssiDbm, double snrDb, double atMs, bool crcBad)
        {
            var data = new byte[hex.Length / 2];
            for(var i = 0; i < data.Length; i++)
            {
                data[i] = Convert.ToByte(hex.Substring(2 * i, 2), 16);
            }
            injected++;
            var delay = atMs - Now;
            if(delay < 0)
            {
                late++;
                delay = 0;
            }
            // not through Schedule(): the packet is on the air whatever the radio does; the radio decides at its start
            machine.ScheduleAction(TimeInterval.FromMicroseconds((ulong)Math.Max(1.0, delay * 1000.0)), _ => AirPacketStart(data, rssiDbm, snrDb, crcBad));
        }

        private void AirPacketStart(byte[] data, int rssi, double snr, bool crcBad)
        {
            if(mode != ModeRx || receiving)
            {
                missed++;
                return;
            }
            receiving = true;
            var g = gen;
            var air = AirtimeMs(data.Length);
            machine.ScheduleAction(TimeInterval.FromMicroseconds((ulong)Math.Max(1.0, air * 1000.0)), _ =>
            {
                if(g != gen || mode != ModeRx)
                {
                    receiving = false;
                    missed++;
                    return;
                }
                receiving = false;
                rxCount++;
                for(var i = 0; i < data.Length; i++)
                {
                    buffer[(rxBase + i) & 0xFF] = data[i];
                }
                rxPayloadLen = data.Length;
                rxStart = rxBase;
                pktRssi = rssi;
                pktSnr = snr;
                var bits = IrqRxDone;
                if(crcBad && crcOn)
                {
                    bits |= IrqCrcErr;
                }
                if(!rxContinuous)
                {
                    mode = ModeStbyRc;
                    gen++;                          // cancels the timeout of this RX
                }
                Raise(bits);
            });
        }

        // ------------------------------------------------------------------ IRQ, BUSY

        private void Raise(ushort bits)
        {
            irqStatus |= (ushort)(bits & irqMask);
            UpdateDio1();
        }

        private void UpdateDio1()
        {
            DIO1.Set((irqStatus & dio1Mask) != 0);
        }

        private int busyToken;

        private void SetBusyFor(double us)
        {
            Busy.Set(true);
            var t = ++busyToken;
            machine.ScheduleAction(TimeInterval.FromMicroseconds((ulong)Math.Max(1.0, us)), _ =>
            {
                if(t == busyToken)
                {
                    Busy.Set(false);
                }
            });
        }

        // ------------------------------------------------------------------ monitor

        private uint FreqHz()
        {
            // inverse of sx126x_convert_freq_in_hz_to_pll_step: step = f * 2^25 / 32 MHz
            return (uint)Math.Round(rfFreqSteps * XtalHz / (1 << 25));
        }

        public string Info => string.Format(CultureInfo.InvariantCulture,
            "mode={0} type={1} freq={2} irq=0x{3:X4} mask=0x{4:X4} dio1mask=0x{5:X4} busy={6} tx={7} rx={8} injected={9} late={10} missed={11} resets={12} busyViolations={13} unknownOpcodes={14} paramErrors={15} modeViolations={16}",
            mode, packetType, FreqHz(), irqStatus, irqMask, dio1Mask, Busy.IsSet ? 1 : 0, txCount, rxCount, injected, late, missed, resets, busyViolations, unknownOps, paramErrors, modeViolations);

        public string Config => string.Format(CultureInfo.InvariantCulture,
            "freq={0} sf={1} bw={2} cr={3} ldro={4} preamble={5} implicit={6} crc={7} iq={8} power={9} sync={10:X2}{11:X2} txbase={12} rxbase={13}",
            FreqHz(), sf, (int)BwHz(bwCode), cr, ldro, preamble, headerImplicit ? 1 : 0, crcOn ? 1 : 0, invertIq ? 1 : 0, txPower,
            regs.ContainsKey(0x0740) ? regs[0x0740] : 0, regs.ContainsKey(0x0741) ? regs[0x0741] : 0, txBase, rxBase);

        public string TxLog
        {
            get
            {
                var s = txLog.ToString();
                txLog.Clear();
                return s;
            }
        }

        // ------------------------------------------------------------------ the 20 simulated nodes

        // CMD -> ACK with duplicate rejection). Replies start TurnaroundMs (virtual) after the gateway's frame ends.
        public double TurnaroundMs { get; set; } = 150;
        public bool NodesEnabled { get; set; }
        private class SimNode
        {
            public bool Online = true;
            public int LossUp, LossDown;
            public byte[] Sample = new byte[] { 0x09, 0x29, 0x1A, 0x2C, 0x0F, 0xA0, 0x00 };   // 23.45 C, 67.00 %, 4000 mV, flags 0
            public int Seq = 0;
            public bool Unacked;
            public int LastCmdSeq = -1;
            public int Polls, Replies, Lost, Cmds, CmdDup, Acks, Ignored;
            public readonly List<string> CmdTexts = new List<string>();
        }
        private readonly SimNode[] nodes = MakeNodes();
        private Random rng = new Random(1);
        private static SimNode[] MakeNodes() { var a = new SimNode[21]; for(var i = 1; i <= 20; i++) { a[i] = new SimNode(); } return a; }

        public void NodesEnable(bool on) { NodesEnabled = on; }
        public void NodeSeed(int seed) { rng = new Random(seed); }
        public void NodeSet(int n, int online, int lossUp, int lossDown)
        {
            if(n < 1 || n > 20) { return; }
            nodes[n].Online = online != 0; nodes[n].LossUp = lossUp; nodes[n].LossDown = lossDown;
        }
        public void NodeSample(int n, string hex)
        {
            if(n < 1 || n > 20) { return; }
            var d = new byte[hex.Length / 2];
            for(var i = 0; i < d.Length; i++) { d[i] = Convert.ToByte(hex.Substring(2 * i, 2), 16); }
            nodes[n].Sample = d;
        }
        public string NodeInfo
        {
            get
            {
                var sb = new StringBuilder();
                for(var i = 1; i <= 20; i++)
                {
                    var x = nodes[i];
                    sb.AppendFormat("{0} online={1} polls={2} replies={3} lost={4} acks={5} cmds={6} cmdDup={7} ignored={8} seq={9}\n", i, x.Online ? 1 : 0, x.Polls, x.Replies, x.Lost, x.Acks, x.Cmds, x.CmdDup, x.Ignored, x.Seq);
                }
                return sb.ToString();
            }
        }
        public string NodeCmds(int n) => (n < 1 || n > 20) ? "" : string.Join(";", nodes[n].CmdTexts);

        private static ushort Crc16(byte[] d, int n)
        {
            ushort crc = 0xFFFF;
            for(var i = 0; i < n; i++)
            {
                crc ^= d[i];
                for(var b = 0; b < 8; b++) { crc = (ushort)((crc & 1) != 0 ? (crc >> 1) ^ 0xA001 : crc >> 1); }
            }
            return crc;
        }

        private byte[] Frame(int type, int src, int dst, int seq, byte[] payload)
        {
            var f = new byte[6 + payload.Length + 2];
            f[0] = 0xC7; f[1] = (byte)((1 << 4) | type); f[2] = (byte)src; f[3] = (byte)dst; f[4] = (byte)seq; f[5] = (byte)payload.Length;
            Array.Copy(payload, 0, f, 6, payload.Length);
            var c = Crc16(f, 6 + payload.Length);
            f[6 + payload.Length] = (byte)c; f[7 + payload.Length] = (byte)(c >> 8);
            return f;
        }

        private void NodeReply(SimNode x, byte[] frame)
        {
            if(rng.Next(100) < x.LossUp) { x.Lost++; return; }
            x.Replies++;
            var delay = TurnaroundMs;
            machine.ScheduleAction(TimeInterval.FromMicroseconds((ulong)(delay * 1000.0)), _ => AirPacketStart(frame, -80, 6.0, false));
        }

        // a gateway frame has been sent (called at TxDone)
        private void NodesOnFrame(byte[] f)
        {
            if(!NodesEnabled || f.Length < 8 || f[0] != 0xC7 || (f[1] >> 4) != 1) { return; }
            var len = f[5];
            if(f.Length != 8 + len || Crc16(f, 6 + len) != (ushort)(f[6 + len] | (f[7 + len] << 8))) { return; }
            int type = f[1] & 0x0F, src = f[2], dst = f[3], seq = f[4];
            if(src != 0 || dst < 1 || dst > 20) { return; }
            var x = nodes[dst];
            if(!x.Online || rng.Next(100) < x.LossDown) { x.Ignored++; return; }
            if(type == 1)          // POLL
            {
                x.Polls++;
                if(!x.Unacked) { x.Seq = (x.Seq + 1) & 0xFF; x.Unacked = true; }
                NodeReply(x, Frame(2, dst, 0, x.Seq, x.Sample));
            }
            else if(type == 3)     // ACK of a DATA frame
            {
                if(x.Unacked && seq == x.Seq) { x.Unacked = false; }
                x.Acks++;
            }
            else if(type == 4)     // CMD
            {
                if(seq == x.LastCmdSeq) { x.CmdDup++; }
                else { x.LastCmdSeq = seq; x.Cmds++; x.CmdTexts.Add(Encoding.ASCII.GetString(f, 6, len)); }
                NodeReply(x, Frame(3, dst, 0, seq, new byte[0]));
            }
        }

        private readonly IMachine machine;
        private readonly byte[] buffer = new byte[256];
        private readonly Dictionary<int, byte> regs = new Dictionary<int, byte>();
        private readonly List<byte> parms = new List<byte>();
        private readonly StringBuilder txLog = new StringBuilder();
        private bool nssLow, nreset = true, receiving, rxContinuous;
        private int frameIdx, mode, gen;
        private byte opcode, packetType, lastCmdStatus;
        private uint rfFreqSteps;
        private int sf, bwCode, cr, ldro, preamble, payloadLen, rampTime, txBase, rxBase, rxPayloadLen, rxStart;
        private bool headerImplicit, crcOn, invertIq;
        private int txPower;
        private ushort irqMask, irqStatus, dio1Mask, devErrors;
        private double pktRssi, pktSnr;
        private int busyViolations, unknownOps, paramErrors, modeViolations, resets;
        private int late, missed, mismatch, rxCount, txCount, injected;
    }
}
