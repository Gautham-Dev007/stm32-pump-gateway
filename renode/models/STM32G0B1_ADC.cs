using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using Antmicro.Renode.Core;
using Antmicro.Renode.Exceptions;
using Antmicro.Renode.Logging;
using Antmicro.Renode.Peripherals.Bus;
using Antmicro.Renode.Peripherals.DMA;
using Antmicro.Renode.Peripherals.Timers;
using Antmicro.Renode.Time;

namespace Antmicro.Renode.Peripherals.Analog
{
    public class STM32G0B1_ADC : IDoubleWordPeripheral, IWordPeripheral, IKnownSize, IGPIOReceiver
    {
        public STM32G0B1_ADC(IMachine machine, IDMA dma = null, int dmaRequestId = 5,
            long pclkHz = 64000000, long asyncClockHz = 64000000, double vdda = 3.3)
        {
            this.machine = machine;
            this.dma = dma;
            this.dmaRequestId = dmaRequestId;
            this.pclkHz = pclkHz;
            this.asyncClockHz = asyncClockHz;
            this.vdda = vdda;
            IRQ = new GPIO();
            for(var i = 0; i < ChannelCount; i++)
            {
                sources[i] = new SignalSource();
            }
            conversionTimer = new LimitTimer(machine.ClockSource, 1000000, this, "conversion",
                limit: 1, direction: Direction.Ascending, enabled: false, workMode: WorkMode.OneShot, eventEnabled: true);
            conversionTimer.LimitReached += OnConversionDone;
            Reset();
        }

        public GPIO IRQ { get; }
        public long Size => 0x400;

        // ---------------- Signal sources (call from the Renode monitor) ----------------

        // Constant voltage on an external channel.
        public void SetChannelVoltage(int channel, double volts)
        {
            var s = Source(channel);
            s.Offset = volts;
            s.Harmonics.Clear();
            s.Samples = null;
        }

        // offset + amplitude*sin(2*pi*f*t + phase); clears harmonics and sample files.
        public void SetChannelSine(int channel, double offsetVolts, double amplitudeVolts, double frequencyHz, double phaseDegrees)
        {
            var s = Source(channel);
            s.Offset = offsetVolts;
            s.Frequency = frequencyHz;
            s.Harmonics.Clear();
            s.Harmonics.Add(new Harmonic { Order = 1, Amplitude = amplitudeVolts, PhaseRad = phaseDegrees * Math.PI / 180 });
            s.Samples = null;
        }

        // Adds amplitude*sin(2*pi*order*f*t + phase) on top of the sine.
        public void AddChannelHarmonic(int channel, int order, double amplitudeVolts, double phaseDegrees)
        {
            Source(channel).Harmonics.Add(new Harmonic { Order = order, Amplitude = amplitudeVolts, PhaseRad = phaseDegrees * Math.PI / 180 });
        }

        // Multiplies the AC part (sine + harmonics, not the offset) of a channel: 0 = no signal.
        // Used by PumpContactors (renode/models/PumpContactors.cs) so that line current flows
        // only while the firmware has closed the main contactor.
        public void SetChannelScale(int channel, double scale)
        {
            Source(channel).Scale = scale;
        }

        public double GetChannelScale(int channel) => Source(channel).Scale;

        // Gaussian noise (RMS volts) added to every conversion of this channel.
        public void SetChannelNoise(int channel, double rmsVolts)
        {
            Source(channel).NoiseRms = rmsVolts;
        }

        // One voltage per line, played back at sampleRateHz and looped.
        public void LoadChannelSamples(int channel, string path, double sampleRateHz)
        {
            var list = new List<double>();
            foreach(var line in File.ReadAllLines(path))
            {
                var t = line.Trim();
                if(t.Length == 0 || t.StartsWith("#"))
                {
                    continue;
                }
                list.Add(double.Parse(t.Split(',')[0], CultureInfo.InvariantCulture));
            }
            var s = Source(channel);
            s.Samples = list.ToArray();
            s.SampleRate = sampleRateHz;
        }

        // Analog supply (VDDA = VREF+) in volts: scales every conversion. VREFINT stays 1.212 V,
        // so firmware that compensates with VREFINT reads the same input voltages at any VDDA.
        public double Vdda
        {
            get => vdda;
            set => vdda = value;
        }

        // Die temperature used for channel 12 (default 25 C).
        public double TemperatureCelsius { get; set; } = 25.0;
        // Battery voltage used for channel 14 (VBAT/3), default 3.0 V.
        public double VbatVolts { get; set; } = 3.0;
        // Number of conversions done since reset (for tests).
        public ulong ConversionCount { get; private set; }

        // Software stand-in for an external trigger input (TRGx), for tests.
        public void Trigger(int trg)
        {
            OnGPIO(trg, true);
            OnGPIO(trg, false);
        }

        // ---------------- Bus interface ----------------

        public uint ReadDoubleWord(long offset)
        {
            switch(offset)
            {
            case ISR: return isr;
            case IER: return ier;
            case CR: return cr;
            case DR:
                isr &= ~EOC;
                UpdateIrq();
                return dr;
            default:
                return store.TryGetValue(offset, out var v) ? v : 0;
            }
        }

        public void WriteDoubleWord(long offset, uint value)
        {
            switch(offset)
            {
            case ISR:
                isr &= ~value; // write 1 to clear
                break;
            case IER:
                ier = value;
                break;
            case CR:
                WriteCr(value);
                break;
            case CFGR1:
            case CHSELR:
                store[offset] = value;
                isr |= CCRDY; // channel configuration applied
                break;
            case DR:
                break; // read-only
            default:
                store[offset] = value;
                break;
            }
            UpdateIrq();
        }

        public ushort ReadWord(long offset) => (ushort)ReadDoubleWord(offset);
        public void WriteWord(long offset, ushort value) => WriteDoubleWord(offset, value);

        public void Reset()
        {
            conversionTimer.Enabled = false;
            store.Clear();
            isr = 0;
            ier = 0;
            cr = 0;
            dr = 0;
            converting = false;
            sequence.Clear();
            sequenceIndex = 0;
            ConversionCount = 0;
            batch = false;
            timeOffset = 0;
            IRQ.Unset();
        }

        // External trigger inputs: number = EXTSEL value (TRG0..TRG7).
        public void OnGPIO(int number, bool value)
        {
            var previous = triggerLevel[number & 7];
            triggerLevel[number & 7] = value;
            var exten = (Reg(CFGR1) >> 10) & 3;
            var extsel = (Reg(CFGR1) >> 6) & 7;
            if(exten == 0 || number != extsel || (cr & ADSTART) == 0 || converting)
            {
                return;
            }
            var rising = value && !previous;
            var falling = !value && previous;
            if((exten == 1 && rising) || (exten == 2 && falling) || (exten == 3 && (rising || falling)))
            {
                StartConversions();
            }
        }

        // ---------------- Control ----------------

        private void WriteCr(uint value)
        {
            cr = (cr & ~ADVREGEN) | (value & ADVREGEN);

            if((value & ADCAL) != 0 && (cr & ADEN) == 0)
            {
                // Calibration completes at once: an ideal converter needs no offset correction,
                // so a fixed mid-range factor is reported (HAL only stores it).
                store[CALFACT] = CalibrationFactor;
                dr = CalibrationFactor;
                isr |= EOCAL;
                this.Log(LogLevel.Debug, "Calibration done, CALFACT = 0x{0:X}", CalibrationFactor);
            }
            if((value & ADEN) != 0 && (cr & ADEN) == 0)
            {
                cr |= ADEN;
                isr |= ADRDY;
            }
            if((value & ADDIS) != 0 && (cr & ADEN) != 0)
            {
                StopConversions();
                cr &= ~ADEN;
            }
            if((value & ADSTP) != 0)
            {
                StopConversions();
            }
            if((value & ADSTART) != 0 && (cr & ADEN) != 0 && (cr & ADSTART) == 0)
            {
                cr |= ADSTART;
                var exten = (Reg(CFGR1) >> 10) & 3;
                if(exten == 0)
                {
                    StartConversions();
                }
                // otherwise wait for the selected trigger edge (OnGPIO)
            }
        }

        private void StopConversions()
        {
            conversionTimer.Enabled = false;
            converting = false;
            cr &= ~ADSTART;
        }

        private void StartConversions()
        {
            if(sequenceIndex == 0 || sequenceIndex >= sequence.Count)
            {
                BuildSequence();
                sequenceIndex = 0;
            }
            if(sequence.Count == 0)
            {
                this.Log(LogLevel.Warning, "ADSTART with no channel selected");
                cr &= ~ADSTART;
                return;
            }
            converting = true;
            ScheduleNext();
        }

        private void BuildSequence()
        {
            sequence.Clear();
            var chselr = Reg(CHSELR);
            if(((Reg(CFGR1) >> 21) & 1) == 0)
            {
                // CHSELRMOD = 0: bitmap of channels 0..18, scanned up or down (SCANDIR).
                var backward = ((Reg(CFGR1) >> 2) & 1) != 0;
                for(var i = 0; i < ChannelCount; i++)
                {
                    var ch = backward ? ChannelCount - 1 - i : i;
                    if(((chselr >> ch) & 1) != 0)
                    {
                        sequence.Add(ch);
                    }
                }
            }
            else
            {
                // CHSELRMOD = 1: SQ1..SQ8, 4 bits each, 0xF ends the sequence.
                for(var i = 0; i < 8; i++)
                {
                    var ch = (int)((chselr >> (4 * i)) & 0xF);
                    if(ch == 0xF)
                    {
                        break;
                    }
                    sequence.Add(ch);
                }
            }
        }

        // Batch mode (performance): when nothing can observe the individual conversions of a
        // sequence - DMA collects the results, no EOC/EOSMP/OVR interrupt is enabled, not
        // discontinuous - the whole sequence completes in ONE timer event at its end time. Each
        // channel is still sampled at its own conversion end instant (timeOffset), converted and
        // handed to the DMA in order, exactly as in per-conversion mode. Cuts the event rate
        // 12x for the gateway's 12-channel scans. Only firmware polling ISR.EOC in the middle of
        // a DMA scan could tell the difference. BatchScans = false restores per-conversion events.
        public bool BatchScans { get; set; } = true;

        private bool BatchEligible()
        {
            var cfgr1 = Reg(CFGR1);
            return BatchScans && dma != null && (cfgr1 & DMAEN) != 0 && ((cfgr1 >> 16) & 1) == 0
                && (ier & (EOC | EOSMP | OVR)) == 0;
        }

        private void ScheduleNext()
        {
            var ratio = OversamplingRatio();
            batch = sequenceIndex == 0 && BatchEligible();
            var halfCycles = 0;
            if(batch)
            {
                foreach(var c in sequence)
                {
                    halfCycles += ConversionHalfCycles(c) * ratio;
                }
            }
            else
            {
                halfCycles = ConversionHalfCycles(sequence[sequenceIndex]) * ratio;
            }
            var fadc = AdcClockHz();
            // The timer counts half ADC-clock cycles, so frequency = 2 * f_ADC.
            conversionTimer.Enabled = false;
            conversionTimer.Frequency = (ulong)(2 * fadc);
            conversionTimer.Value = 0;
            conversionTimer.Limit = (ulong)Math.Max(1, halfCycles);
            conversionTimer.Enabled = true;
        }

        private void OnConversionDone()
        {
            if(!converting)
            {
                return;
            }
            bool endOfSequence;
            if(batch)
            {
                var ratio = OversamplingRatio();
                var fadc = AdcClockHz();
                var remaining = 0;
                for(var i = sequenceIndex; i < sequence.Count; i++)
                {
                    remaining += ConversionHalfCycles(sequence[i]) * ratio;
                }
                do
                {
                    remaining -= ConversionHalfCycles(sequence[sequenceIndex]) * ratio;
                    timeOffset = -remaining / (2.0 * fadc);   // this conversion ended earlier
                    endOfSequence = CompleteConversion();
                }
                while(!endOfSequence);
                timeOffset = 0;
            }
            else
            {
                endOfSequence = CompleteConversion();
            }

            var cfgr1 = Reg(CFGR1);
            var continuous = ((cfgr1 >> 13) & 1) != 0;
            var discontinuous = ((cfgr1 >> 16) & 1) != 0;
            var external = ((cfgr1 >> 10) & 3) != 0;

            if(!endOfSequence && !discontinuous)
            {
                ScheduleNext();               // rest of this sequence
            }
            else if(endOfSequence && continuous && !discontinuous)
            {
                ScheduleNext();               // CONT: start again immediately
            }
            else
            {
                converting = false;           // wait for the next trigger / ADSTART
                if(endOfSequence && !external)
                {
                    cr &= ~ADSTART;           // single software sequence finished
                }
            }
        }

        // One conversion: result, flags, DMA request. Returns true at the end of the sequence.
        private bool CompleteConversion()
        {
            var ch = sequence[sequenceIndex];
            var result = Convert(ch);
            ConversionCount++;

            var ovrmod = ((Reg(CFGR1) >> 12) & 1) != 0;
            if((isr & EOC) != 0)
            {
                isr |= OVR;               // previous result was never read
                if(ovrmod)
                {
                    dr = result;          // OVRMOD = 1: overwrite
                }
            }
            else
            {
                dr = result;
            }
            isr |= EOSMP | EOC;

            sequenceIndex++;
            var endOfSequence = sequenceIndex >= sequence.Count;
            if(endOfSequence)
            {
                isr |= EOS;
                sequenceIndex = 0;
            }
            UpdateIrq();

            if((Reg(CFGR1) & DMAEN) != 0 && dma != null)
            {
                dma.RequestTransfer(dmaRequestId);
            }
            return endOfSequence;
        }

        // ---------------- Conversion ----------------

        private uint Convert(int ch)
        {
            var bits = ResolutionBits();
            var max = (1 << bits) - 1;
            var ratio = OversamplingRatio();
            long sum = 0;
            for(var i = 0; i < ratio; i++)
            {
                var v = Math.Max(0.0, Math.Min(vdda, ChannelVolts(ch)));
                sum += (long)Math.Round(v / vdda * max);
            }
            long code;
            var cfgr2 = Reg(CFGR2);
            if((cfgr2 & 1) != 0)
            {
                var shift = (int)((cfgr2 >> 5) & 0xF);  // OVSS
                code = sum >> shift;
            }
            else
            {
                code = sum;
            }
            if(((Reg(CFGR1) >> 5) & 1) != 0 && bits > 6)  // ALIGN left
            {
                code <<= 16 - bits;
            }
            return (uint)(code & 0xFFFF);
        }

        private double ChannelVolts(int ch)
        {
            var ccr = Reg(CCR);
            switch(ch)
            {
            case 12:
                // Temperature sensor: 0.760 V at 30 C, 2.5 mV/C (typical values; must agree with the
                // TS_CAL1/TS_CAL2 words written by g0b1_board.resc).
                return ((ccr >> 23) & 1) != 0 ? 0.760 + 0.0025 * (TemperatureCelsius - 30.0) : 0.0;
            case 13:
                // VREFINT 1.212 V (agrees with VREFINT_CAL = 1654 at 3.0 V).
                return ((ccr >> 22) & 1) != 0 ? 1.212 : 0.0;
            case 14:
                return ((ccr >> 24) & 1) != 0 ? VbatVolts / 3.0 : 0.0;
            default:
                return sources[ch].Volts(machine.ElapsedVirtualTime.TimeElapsed.TotalSeconds + timeOffset, random);
            }
        }

        private int ResolutionBits()
        {
            switch((Reg(CFGR1) >> 3) & 3)
            {
            case 0: return 12;
            case 1: return 10;
            case 2: return 8;
            default: return 6;
            }
        }

        private int OversamplingRatio()
        {
            var cfgr2 = Reg(CFGR2);
            return (cfgr2 & 1) != 0 ? 2 << (int)((cfgr2 >> 2) & 7) : 1;   // OVSR: 2^(OVSR+1)
        }

        // Sampling time + conversion time, in half ADC clock cycles.
        private int ConversionHalfCycles(int ch)
        {
            var smpr = Reg(SMPR);
            var useSmp2 = ((smpr >> (8 + ch)) & 1) != 0;
            var smp = (int)(useSmp2 ? (smpr >> 4) & 7 : smpr & 7);
            int[] samplingHalfCycles = { 3, 7, 15, 25, 39, 79, 159, 321 };  // 1.5 .. 160.5 cycles
            var conversionHalfCycles = 2 * ResolutionBits() + 1;            // 12.5 cycles at 12 bits
            return samplingHalfCycles[smp] + conversionHalfCycles;
        }

        private double AdcClockHz()
        {
            switch((Reg(CFGR2) >> 30) & 3)
            {
            case 1: return pclkHz / 2.0;
            case 2: return pclkHz / 4.0;
            case 3: return pclkHz;
            default:
                int[] presc = { 1, 2, 4, 6, 8, 10, 12, 16, 32, 64, 128, 256 };
                var p = (int)((Reg(CCR) >> 18) & 0xF);
                return asyncClockHz / (double)presc[Math.Min(p, presc.Length - 1)];
            }
        }

        private void UpdateIrq()
        {
            IRQ.Set((isr & ier) != 0);
        }

        private uint Reg(long offset) => store.TryGetValue(offset, out var v) ? v : 0;

        private SignalSource Source(int channel)
        {
            if(channel < 0 || channel >= ChannelCount || channel == 12 || channel == 13 || channel == 14)
            {
                throw new RecoverableException($"Channel {channel} is not an external input (use 0..11, 15..18)");
            }
            return sources[channel];
        }

        private class Harmonic
        {
            public int Order;
            public double Amplitude;
            public double PhaseRad;
        }

        private class SignalSource
        {
            public double Offset;
            public double Frequency;
            public double NoiseRms;
            public readonly List<Harmonic> Harmonics = new List<Harmonic>();
            public double[] Samples;
            public double SampleRate;
            public double Scale = 1.0;

            public double Volts(double t, Random rng)
            {
                double v;
                if(Samples != null && Samples.Length > 0)
                {
                    v = Samples[(long)(t * SampleRate) % Samples.Length];
                }
                else
                {
                    v = Offset;
                    foreach(var h in Harmonics)
                    {
                        v += Scale * h.Amplitude * Math.Sin(2 * Math.PI * h.Order * Frequency * t + h.PhaseRad);
                    }
                }
                if(NoiseRms > 0)
                {
                    // Box-Muller transform for Gaussian noise.
                    var u1 = 1.0 - rng.NextDouble();
                    var u2 = rng.NextDouble();
                    v += NoiseRms * Math.Sqrt(-2.0 * Math.Log(u1)) * Math.Cos(2 * Math.PI * u2);
                }
                return v;
            }
        }

        private readonly IMachine machine;
        private readonly IDMA dma;
        private readonly int dmaRequestId;
        private readonly long pclkHz;
        private readonly long asyncClockHz;
        private double vdda;
        private readonly LimitTimer conversionTimer;
        private readonly Dictionary<long, uint> store = new Dictionary<long, uint>();
        private readonly SignalSource[] sources = new SignalSource[ChannelCount];
        private readonly List<int> sequence = new List<int>();
        private readonly bool[] triggerLevel = new bool[8];
        private bool batch;          // the running sequence completes in one event (BatchScans)
        private double timeOffset;   // seconds, <= 0: when the conversion being completed ended
        private readonly Random random = new Random(12345);  // fixed seed: reproducible runs
        private uint isr, ier, cr, dr;
        private bool converting;
        private int sequenceIndex;

        private const int ChannelCount = 19;
        private const uint CalibrationFactor = 0x40;

        private const long ISR = 0x00, IER = 0x04, CR = 0x08, CFGR1 = 0x0C, CFGR2 = 0x10, SMPR = 0x14;
        private const long CHSELR = 0x28, DR = 0x40, CALFACT = 0xB4, CCR = 0x308;

        private const uint ADRDY = 1u << 0, EOSMP = 1u << 1, EOC = 1u << 2, EOS = 1u << 3, OVR = 1u << 4;
        private const uint EOCAL = 1u << 11, CCRDY = 1u << 13;
        private const uint ADEN = 1u << 0, ADDIS = 1u << 1, ADSTART = 1u << 2, ADSTP = 1u << 4;
        private const uint ADVREGEN = 1u << 28, ADCAL = 1u << 31;
        private const uint DMAEN = 1u << 0;
    }
}
