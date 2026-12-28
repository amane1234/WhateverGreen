//
//  kern_igfx_dpst.hpp
//  WhateverGreen
//
//  What a dimmer backlight costs the picture and how to make up for it (igfxdpst). No kernel types, so that Tests/DPST can
//  run it on the host. The includer provides the fixed width integer types.
//

#ifndef kern_igfx_dpst_hpp
#define kern_igfx_dpst_hpp

namespace DPST {
	static constexpr unsigned Bins = 32;		///< of the histogram: pixels by their largest color component
	static constexpr unsigned Entries = 33;		///< of the enhancement table: a factor for the component at i / 32
	static constexpr uint32_t One = 512;		///< 1.0 in the table (1 integer and 9 fraction bits)
	static constexpr uint32_t MaxCut = 30;		///< the most the backlight is ever reduced, in percent
	static constexpr uint32_t BrightPermille = 30;	///< pixels that may lose some brightness

	/**
	 *  The factor for a pixel value that gives the same light with the backlight reduced by i percent: (1 - i / 100) ^ (-1 / 2.2)
	 */
	static constexpr uint16_t Gain[MaxCut + 1] {
		512, 514, 517, 519, 522, 524, 527, 529, 532, 534, 537,
		540, 543, 545, 548, 551, 554, 557, 560, 563, 567, 570,
		573, 577, 580, 584, 587, 591, 594, 598, 602
	};

	/**
	 *  The value (in 1/8192) up to which a cut is made up for completely
	 */
	inline uint32_t limit(uint32_t cut) {
		return 8192 * One / Gain[cut];
	}

	/**
	 *  Pixels that may be above limit(cut): the whole bin it falls into, as white is at the very end of the last one
	 */
	inline uint64_t brighter(const uint32_t (&histogram)[Bins], uint32_t cut) {
		const uint32_t from = limit(cut);
		uint64_t sum = 0;
		for (unsigned i = 0; i < Bins; ++i)
			if (from < (i + 1) * 256)
				sum += histogram[i];
		return sum;
	}

	/**
	 *  @return The largest reduction in percent, at most `most`, that touches few enough pixels
	 */
	inline uint32_t possibleCut(const uint32_t (&histogram)[Bins], uint32_t most) {
		uint64_t total = 0;
		for (auto count : histogram)
			total += count;
		if (!total)
			return 0;
		uint32_t cut = most < MaxCut ? most : MaxCut;
		while (cut && brighter(histogram, cut) * 1000 > total * BrightPermille)
			--cut;
		return cut;
	}

	/**
	 *  The table for a cut. Above 7/8 of limit(cut) the factor falls to 1.0 at white, so that bright shades stay apart
	 *  instead of all turning white.
	 */
	inline void table(uint32_t cut, uint16_t (&entries)[Entries]) {
		const uint32_t gain = Gain[cut], knee = limit(cut) / 8 * 7;
		const uint32_t reached = knee * gain / One;
		for (unsigned i = 0; i < Entries; ++i) {
			const uint32_t value = i * 256;
			if (value <= knee) {
				entries[i] = static_cast<uint16_t>(gain);
				continue;
			}
			const uint32_t shown = reached + (8192 - reached) * (value - knee) / (8192 - knee);
			entries[i] = static_cast<uint16_t>((shown * One + value / 2) / value);
		}
	}

	inline uint32_t duty(uint32_t requested, uint32_t cut) {
		return static_cast<uint32_t>((static_cast<uint64_t>(requested) * (100 - cut) + 50) / 100);
	}

	/**
	 *  How the cut follows the picture: up again quickly when it gets brighter, down slowly and only when it stays dark
	 */
	struct Ramp {
		static constexpr uint32_t Settle = 5;		///< looks in a row that allow a larger cut
		static constexpr uint32_t Hysteresis = 2;	///< percent
		static constexpr uint32_t StepUp = 3, StepDown = 1;

		uint32_t cut {0}, target {0}, quiet {0};

		void look(uint32_t possible) {
			if (possible < target || possible < cut) {
				target = possible;
				quiet = 0;
			} else if (possible >= target + Hysteresis) {
				if (++quiet >= Settle) {
					target = possible;
					quiet = 0;
				}
			} else {
				quiet = 0;
			}
		}

		bool moving() const { return cut != target; }

		uint32_t step() {
			if (cut > target)
				cut -= cut - target < StepUp ? cut - target : StepUp;
			else if (cut < target)
				cut += target - cut < StepDown ? target - cut : StepDown;
			return cut;
		}

		void reset() { *this = Ramp(); }
	};

	/**
	 *  The registers of pipe A. Names and bits as in the DPST patches for i915; Apple's hwSetImageEnhancementFactor uses the
	 *  same ones: it selects the table, sets the additive mode and writes 33 equal factors.
	 */
	static constexpr uint32_t Control = 0x490C0, Bin = 0x490C4, Duty = 0xC8258, Frequency = 0xC8254;
	static constexpr uint32_t HistogramEnable = 1U << 31, TableEnable = 1U << 27, HistogramHSV = 1U << 24,
		FormatMask = 1U << 15, ModeMask = 3U << 13, ModeMultiply = 2U << 13, SelectTable = 1U << 11, IndexMask = 0x7F;
	static constexpr uint32_t TableBits = TableEnable | FormatMask | ModeMask | SelectTable | IndexMask;
	static constexpr uint32_t OurBits = TableEnable | ModeMultiply | SelectTable;
	static constexpr uint32_t BinBusy = 1U << 31, BinData = 0xFFFFFF, FactorMask = 0x3FF;

	/**
	 *  Shares the table and the backlight with Apple's driver, whose writes come through the three functions below. The
	 *  caller serializes everything.
	 */
	struct Engine {
		Ramp ramp;
		bool active {false};		///< the table is ours, also with a cut of 0
		uint32_t appleBits {0};		///< TableBits as Apple's driver wants them
		uint32_t appleFactor {0};
		uint32_t requested {0};		///< the duty Apple's driver wants, 0 while it is unknown or the panel is off

		/**
		 *  If the registers lost their values with the display power, the table is empty: using it would show black
		 */
		template <typename Read, typename Write>
		void checkLost(Read read, Write write) {
			if (!active || (read(Control) & (TableBits & ~IndexMask)) == OurBits)
				return;
			active = false;
			ramp.reset();
			if (requested)
				write(Duty, requested);
		}

		template <typename Read, typename Write>
		void controlWritten(uint32_t value, Read read, Write write) {
			checkLost(read, write);
			if (active) {
				appleBits = value & TableBits;
				value = (value & ~TableBits) | OurBits;
			}
			write(Control, value);
		}

		template <typename Write>
		void binWritten(uint32_t value, Write write) {
			if (!active)
				write(Bin, value);
			else if (value < One) // more is one of our own factors that the driver saved and puts back
				appleFactor = value;
		}

		template <typename Read, typename Write>
		void dutyWritten(uint32_t value, Read read, Write write) {
			requested = value;
			checkLost(read, write);
			write(Duty, active ? duty(value, ramp.cut) : value);
			if (!value && active)
				withdraw(read, write);
		}

		/**
		 *  @return the duty Apple's driver wants where the register holds our reduced one, so that it is not reduced twice
		 */
		uint32_t wanted(uint32_t value) const {
			return active && value == duty(requested, ramp.cut) ? requested : value;
		}

		/**
		 *  Only with the backlight off: the table changes under the old mode
		 */
		template <typename Read, typename Write>
		void withdraw(Read read, Write write) {
			const uint32_t control = read(Control) & ~TableBits;
			write(Control, control | SelectTable);
			for (unsigned i = 0; i < Entries; ++i)
				write(Bin, appleFactor);
			write(Control, control | appleBits);
			active = false;
			ramp.reset();
		}

		/**
		 *  The next step to ramp.target. The table is filled before it is enabled for the first time.
		 */
		template <typename Read, typename Write>
		void step(Read read, Write write) {
			const uint32_t before = ramp.cut, cut = ramp.step();
			uint32_t control = read(Control);
			if (!active) {
				appleBits = control & TableBits;
				write(Control, (control & ~IndexMask) | SelectTable);
				appleFactor = read(Bin) & FactorMask;
			}
			control &= ~TableBits;
			uint16_t entries[Entries];
			table(cut, entries);
			// A mismatch of one step while this runs is the only one that can be seen
			if (cut < before)
				write(Duty, duty(requested, cut));
			write(Control, control | (active ? OurBits : ModeMultiply | SelectTable));
			for (auto entry : entries)
				write(Bin, entry);
			if (!active)
				write(Control, control | OurBits);
			active = true;
			if (cut > before)
				write(Duty, duty(requested, cut));
		}

		/**
		 *  @return true if the histogram was read, false if it is not running yet or busy
		 */
		template <typename Read, typename Write>
		bool histogram(uint32_t (&counts)[Bins], Read read, Write write) {
			const uint32_t control = read(Control);
			if (!(control & HistogramEnable) || !(control & HistogramHSV)) {
				write(Control, control | HistogramEnable | HistogramHSV);
				return false;
			}
			write(Control, control & ~(SelectTable | IndexMask));
			uint32_t busy = 0;
			for (auto &count : counts) {
				const uint32_t value = read(Bin);
				busy |= value;
				count = value & BinData;
			}
			write(Control, control);
			return !(busy & BinBusy);
		}
	};
}

#endif /* kern_igfx_dpst_hpp */
