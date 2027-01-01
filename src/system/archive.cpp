// SPDX-License-Identifier: GPL-3.0-or-later
#include "system/archive.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <optional>
#include <string_view>
#include <vector>

#include <archive.h>
#include <archive_entry.h>

#include "system/files.h"
#include "system/unpacking.h"

namespace fs = std::filesystem;

namespace rt_meshtool {
	namespace {
		constexpr std::string_view mark_7z = "7z\xbc\xaf\x27\x1c", mark_rar4 = { "Rar!\x1a\x07\0", 7 }, mark_rar5 = { "Rar!\x1a\x07\x01\0", 8 };
		constexpr size_t piece = 256 << 10;

		using reader = std::unique_ptr<archive, decltype(&archive_read_free)>;

		struct s_source {
			HANDLE m_file = nullptr;
			int64_t m_size = 0, m_at = 0;
			std::vector<uint8_t> m_buffer = std::vector<uint8_t>(piece);
			std::stop_token m_cancel;
		};

		la_ssize_t read_source(archive* all, void* data, const void** buffer) {
			auto& source = *static_cast<s_source*>(data);
			OVERLAPPED place{};
			place.Offset = static_cast<DWORD>(source.m_at);
			place.OffsetHigh = static_cast<DWORD>(source.m_at >> 32);
			DWORD read = 0;
			if (source.m_cancel.stop_requested() || (!ReadFile(source.m_file, source.m_buffer.data(), static_cast<DWORD>(piece), &read, &place) && GetLastError() != ERROR_HANDLE_EOF)) {
				archive_set_error(all, EIO, "cannot read the archive");
				return ARCHIVE_FATAL;
			}
			source.m_at += read;
			*buffer = source.m_buffer.data();
			return read;
		}

		la_int64_t seek_source(archive*, void* data, la_int64_t offset, int from) {
			auto& source = *static_cast<s_source*>(data);
			const int64_t start = from == SEEK_SET ? 0 : from == SEEK_CUR ? source.m_at : source.m_size;
			if (offset < -start || offset > source.m_size - start)
				return ARCHIVE_FATAL;
			return source.m_at = start + offset;
		}

		la_int64_t skip_source(archive*, void* data, la_int64_t count) {
			auto& source = *static_cast<s_source*>(data);
			count = std::clamp<int64_t>(count, 0, source.m_size - source.m_at);
			source.m_at += count;
			return count;
		}

		// reads numbers of a .rar. behind the end they are 0 and good() is false
		class c_bytes {
		public:
			explicit c_bytes(std::string_view data) : m_data(data) {}
			bool good() const { return m_at <= m_data.size(); }
			size_t at() const { return m_at; }
			void skip(size_t count) { m_at += count; }
			uint8_t byte() { return m_at++ < m_data.size() ? static_cast<uint8_t>(m_data[m_at - 1]) : uint8_t{}; }
			uint64_t fixed(int bytes) {
				uint64_t value = 0;
				for (int i = 0; i < bytes; ++i)
					value |= uint64_t{ byte() } << (8 * i);
				return value;
			}
			uint64_t packed() {
				uint64_t value = 0;
				for (int shift = 0; shift < 63; shift += 7) {
					const auto each = byte();
					value |= uint64_t{ each & 0x7fu } << shift;
					if (!(each & 0x80))
						break;
				}
				return value;
			}

		private:
			std::string_view m_data;
			size_t m_at = 0;
		};

		// libarchive takes a .rar that was cut off for a shorter one. So the blocks are followed to the end here, without what is in them.
		bool is_whole_rar(HANDLE file, uint64_t size, bool old) {
			constexpr int most_blocks = 100'000;
			uint64_t at = old ? mark_rar4.size() : mark_rar5.size();
			for (int i = 0; i < most_blocks && at < size; ++i) {
				char data[64]{};
				OVERLAPPED place{};
				place.Offset = static_cast<DWORD>(at);
				place.OffsetHigh = static_cast<DWORD>(at >> 32);
				DWORD read = 0;
				if (!ReadFile(file, data, sizeof(data), &read, &place))
					return false;
				c_bytes in({ data, read });
				uint64_t type = 0, bytes = 0, head = 0;
				if (old) {
					in.skip(2);
					type = in.byte();
					const auto flags = in.fixed(2);
					head = in.fixed(2);
					if (head < 7)
						return false;
					if (flags & 0x8000)
						bytes = in.fixed(4);
					if ((flags & 0x100) && (type == 0x74 || type == 0x7a)) { // the upper half of a large size
						in.skip(21);
						bytes |= in.fixed(4) << 32;
					}
				} else {
					in.skip(4);
					const auto rest = in.packed();
					head = in.at() + rest;
					if (!rest || rest > size)
						return false;
					type = in.packed();
					const auto flags = in.packed();
					if (flags & 1)
						in.packed();
					if (flags & 2)
						bytes = in.packed();
				}
				if (!in.good() || head > size - at || bytes > size - at - head)
					return false;
				at += head + bytes;
				if (type == (old ? 0x7b : 5))
					return true;
			}
			return old && at == size; // the oldest ones have no block for the end
		}

		// what libarchive does not say in so many words: the first block of a .rar tells of a password for the names and of more parts
		std::optional<unpack_status> refusal_of_rar(std::string_view start) {
			c_bytes in(start);
			if (start.starts_with(mark_rar4)) {
				in.skip(mark_rar4.size() + 2); // and the checksum of the block
				if (in.byte() != 0x73)
					return std::nullopt;
				const auto flags = in.fixed(2);
				return flags & 0x80 ? std::optional(unpack_status::password) : flags & 1 ? std::optional(unpack_status::parts) : std::nullopt;
			}
			in.skip(mark_rar5.size() + 4);
			in.packed();
			const auto type = in.packed(), flags = in.packed();
			if (type == 4)
				return unpack_status::password;
			if (flags & 1)
				in.packed();
			return type == 1 && (in.packed() & 1) ? std::optional(unpack_status::parts) : std::nullopt;
		}

		std::wstring name_of(archive_entry* entry) {
			if (const auto* const name = archive_entry_pathname_utf8(entry))
				return from_utf8(name);
			if (const auto* const wide = archive_entry_pathname_w(entry))
				return wide;
			return {};
		}
	}

	static unpack_status unpack_entries(archive* all, const fs::path& folder, uint64_t packed, const s_unpack_limits& limits, const std::stop_token& cancel) {
		uint64_t total = 0;
		uint32_t count = 0;
		const auto failure = [&] {
			return cancel.stop_requested() ? unpack_status::cancelled : archive_read_has_encrypted_entries(all) > 0 ? unpack_status::password :
				archive_errno(all) == ENOMEM ? unpack_status::too_large : unpack_status::damaged;
		};
		const auto too_large = [&](uint64_t bytes) { return bytes > limits.m_bytes || (bytes > limits.m_free_bytes && bytes / limits.m_ratio > packed); };
		std::vector<uint8_t> buffer(piece);
		for (;;) {
			if (cancel.stop_requested())
				return unpack_status::cancelled;
			archive_entry* entry = nullptr;
			const int found = archive_read_next_header(all, &entry);
			if (found == ARCHIVE_EOF)
				return count ? unpack_status::done : unpack_status::damaged;
			if (found < ARCHIVE_WARN)
				return failure();
			if (++count > limits.m_files)
				return unpack_status::too_large;
			if (archive_entry_is_encrypted(entry))
				return unpack_status::password;
			const auto kind = archive_entry_filetype(entry);
			const bool is_folder = kind == AE_IFDIR;
			const auto path = safe_path(name_of(entry));
			if (path.empty() || (!is_folder && kind != AE_IFREG) || archive_entry_hardlink_w(entry) || archive_entry_symlink_w(entry))
				return unpack_status::not_supported; // no links
			const bool known = archive_entry_size_is_set(entry) != 0;
			const auto size = static_cast<uint64_t>((std::max)(archive_entry_size(entry), la_int64_t{ 0 }));
			if (!is_folder && known && (size > limits.m_bytes || too_large(total + size)))
				return unpack_status::too_large;
			file_handle file(nullptr, &CloseHandle);
			if (const auto status = make_entry(folder, path, is_folder, file); status != unpack_status::done)
				return status;
			if (is_folder)
				continue;

			uint64_t written = 0;
			for (;;) {
				if (cancel.stop_requested())
					return unpack_status::cancelled;
				const auto read = archive_read_data(all, buffer.data(), buffer.size());
				if (!read)
					break;
				if (read < 0)
					return failure();
				const auto bytes = static_cast<uint64_t>(read);
				if (known && bytes > size - written)
					return unpack_status::damaged;
				if (too_large(total + bytes))
					return unpack_status::too_large;
				DWORD stored = 0;
				if (!WriteFile(file.get(), buffer.data(), static_cast<DWORD>(bytes), &stored, nullptr))
					return status_of_windows(GetLastError());
				if (stored != bytes)
					return unpack_status::disk_full;
				written += bytes;
				total += bytes;
			}
			if (known && written != size)
				return unpack_status::damaged;
		}
	}

	bool is_archive(const fs::path& path) {
		const auto ending = path.extension();
		return std::ranges::any_of(std::array{ L".zip", L".7z", L".rar" }, [&](const wchar_t* each) { return !_wcsicmp(ending.c_str(), each); });
	}

	s_unpacked unpack_archive(const fs::path& path, const fs::path& models, std::stop_token cancel, const s_unpack_limits& limits) {
		const auto file = open_file(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, OPEN_EXISTING);
		LARGE_INTEGER size{};
		if (!file || !GetFileSizeEx(file.get(), &size))
			return { unpack_status::no_access };
		char start[64]{};
		DWORD read = 0;
		if (!ReadFile(file.get(), start, sizeof(start), &read, nullptr))
			return { unpack_status::no_access };
		const std::string_view first(start, read);
		const bool rar = first.starts_with(mark_rar4) || first.starts_with(mark_rar5);
		if (!rar && !first.starts_with(mark_7z))
			return unpack_zip(path, models, std::move(cancel), limits);
		if (static_cast<uint64_t>(size.QuadPart) > largest_archive)
			return { unpack_status::too_large };
		if (rar) {
			if (const auto refusal = refusal_of_rar(first))
				return { *refusal };
			if (!is_whole_rar(file.get(), static_cast<uint64_t>(size.QuadPart), first.starts_with(mark_rar4)))
				return { unpack_status::damaged };
		}

		s_source source{ file.get(), size.QuadPart };
		source.m_cancel = cancel;
		const reader all(archive_read_new(), &archive_read_free);
		if (!all)
			return { unpack_status::too_large };
		const bool ready = (!rar ? archive_read_support_format_7zip(all.get()) : first.starts_with(mark_rar5) ? archive_read_support_format_rar5(all.get()) :
			archive_read_support_format_rar(all.get())) == ARCHIVE_OK;
		archive_read_set_read_callback(all.get(), read_source);
		archive_read_set_seek_callback(all.get(), seek_source);
		archive_read_set_skip_callback(all.get(), skip_source);
		archive_read_set_callback_data(all.get(), &source);
		if (!ready || archive_read_open1(all.get()) != ARCHIVE_OK)
			return { cancel.stop_requested() ? unpack_status::cancelled : unpack_status::damaged };

		s_unpacked result;
		if (const auto status = make_place(path, models, result); status != unpack_status::done)
			return { status };
		if (const auto status = unpack_entries(all.get(), result.m_folder, static_cast<uint64_t>(size.QuadPart), limits, cancel); status != unpack_status::done)
			return { status };
		result.m_status = unpack_status::done;
		return result;
	}

	s_unpacked unpack_archive(const fs::path& path, const fs::path& models, std::stop_token cancel) {
		return unpack_archive(path, models, std::move(cancel), {});
	}
}
