// SPDX-License-Identifier: GPL-3.0-or-later
// HIPC message encoding/decoding (the wire format of the Horizon IPC command buffer, thread-local region +0).
// Layouts: https://switchbrew.org/wiki/IPC_Marshalling (HeaderData, SpecialHeader, MapData = A/B/W buffers, PointerData = X,
// ReceiveListData, raw data alignment) cross-checked against libnx sf/hipc.h. Test vectors: tests/data/hipc_vectors.h.
//
// Message word order: [Header0 Header1] [Special header, pid (2 words), copy handles, move handles] [X descriptors, 2 words each]
// [A descriptors, 3 words each] [B] [W] [raw data] [receive list descriptors, 2 words each]
//   Header0: bits 0-15 type, 16-19 X count, 20-23 A count, 24-27 B count, 28-31 W count
//   Header1: bits 0-9 raw size in words, 10-13 receive list flags, 20-30 receive list offset (unused by us), 31 special header present
//   Special: bit 0 pid, 1-4 copy count, 5-8 move count
//   X (pointer) desc: w0 = index[0-3] | addr bits 36-38 << 6 | addr bits 32-35 << 12 | size << 16; w1 = addr low 32
//   A/B/W (map) desc: w0 = size low 32; w1 = addr low 32; w2 = attr[0-1] | addr bits 36-38 << 2 | size bits 32-35 << 24 | addr bits 32-35 << 28
//   Receive list desc: w0 = addr low 32; w1 = addr bits 32-47 | size << 16
// Raw data: CMIF messages (types 0 response, 1, 3, 4, 5, 6, 7 requests) start the raw section at the next 16-byte boundary measured
// from the message start; the raw section is then [pad][payload][pad][u16 out-pointer sizes] where the two pads always sum to 0x10 bytes.
// TIPC messages (type >= 16) and the close message (type 2) have no alignment padding: raw data follows the descriptors directly.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <new>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace nxrt::hipc {

enum MessageType : uint16_t {
    kInvalid = 0, kInvokeMethod = 1, kRelease = 2, kInvokeManagerMethod = 3, kInvoke2MethodOld = 4, kInvoke2ManagerMethodOld = 5,
    kInvoke2Method = 6, kInvoke2ManagerMethod = 7, kTipcBase = 16,
};

struct PtrDesc { uint64_t addr = 0; uint32_t size = 0; uint32_t index = 0; };     // X
struct BufDesc { uint64_t addr = 0; uint64_t size = 0; uint32_t attr = 0; };      // A / B / W
struct RecvDesc { uint64_t addr = 0; uint32_t size = 0; };                         // receive list entry

// A vector with room for N values in the object itself. Service messages are a handful of descriptors and a short raw
// section; std::vector allocated on every one of them (about 4 heap calls and 100 ns for a buffer request, measured).
// Counts past N spill to the heap, same as a vector. Trivial T only: the bytes are copied.
template <class T, size_t N>
class SmallVec {
public:
    static_assert(std::is_trivially_copyable<T>::value, "SmallVec stores trivial values");
    static_assert(std::is_trivially_destructible<T>::value, "SmallVec does not destroy elements");
    using value_type = T;

    SmallVec() : n_(0), cap_(N), data_(nullptr) { data_ = inl(); }
    SmallVec(std::initializer_list<T> init) : SmallVec() { assign(init.begin(), init.end()); }
    SmallVec(const SmallVec& o) : SmallVec() { assign(o.begin(), o.end()); }
    SmallVec(SmallVec&& o) noexcept : SmallVec() { take(o); }
    ~SmallVec() { release(); }
    SmallVec& operator=(const SmallVec& o) {
        if (this != &o) assign(o.begin(), o.end());
        return *this;
    }
    SmallVec& operator=(SmallVec&& o) noexcept {
        if (this != &o) {
            release();
            data_ = inl();
            n_ = 0;
            cap_ = N;
            take(o);
        }
        return *this;
    }
    template <class A>
    SmallVec& operator=(const std::vector<T, A>& v) {
        assign(v.data(), v.data() + v.size());
        return *this;
    }
    SmallVec& operator=(std::initializer_list<T> init) {
        assign(init.begin(), init.end());
        return *this;
    }

    void clear() { n_ = 0; }
    bool empty() const { return n_ == 0; }
    size_t size() const { return n_; }
    bool spilled() const { return data_ != inl(); }
    T* data() { return data_; }
    const T* data() const { return data_; }
    T& operator[](size_t i) { return data_[i]; }
    const T& operator[](size_t i) const { return data_[i]; }
    T* begin() { return data_; }
    T* end() { return data_ + n_; }
    const T* begin() const { return data_; }
    const T* end() const { return data_ + n_; }

    void push_back(const T& v) {
        if (n_ == cap_) grow(n_ + 1);
        data_[n_++] = v;
    }
    void assign(size_t n, const T& v) {
        if (n > cap_) grow(n);
        for (size_t i = 0; i < n; ++i) data_[i] = v;
        n_ = n;
    }
    template <class It, class = std::enable_if_t<!std::is_integral<It>::value>>
    void assign(It b, It e) {
        if constexpr (std::is_pointer<It>::value) {
            const size_t n = static_cast<size_t>(e - b);
            if (n > cap_) grow(n);
            if (n) std::memcpy(data_, b, n * sizeof(T));
            n_ = n;
        } else {
            size_t n = 0;
            for (It it = b; it != e; ++it) ++n;
            if (n > cap_) grow(n);
            size_t i = 0;
            for (; b != e; ++b, ++i) data_[i] = *b;
            n_ = n;
        }
    }
    void resize(size_t n) { resize(n, T{}); }
    void resize(size_t n, const T& fill) {
        if (n > cap_) grow(n);
        for (size_t i = n_; i < n; ++i) data_[i] = fill;
        n_ = n;
    }
    template <class It, class = std::enable_if_t<!std::is_integral<It>::value>>
    void insert(T* at, It b, It e) {
        const size_t idx = static_cast<size_t>(at - data_);
        size_t add = 0;
        if constexpr (std::is_pointer<It>::value) add = static_cast<size_t>(e - b);
        else for (It it = b; it != e; ++it) ++add;
        if (!add) return;
        if (n_ + add > cap_) grow(n_ + add);
        if (idx < n_) std::memmove(data_ + idx + add, data_ + idx, (n_ - idx) * sizeof(T));
        if constexpr (std::is_pointer<It>::value) {
            if (add) std::memcpy(data_ + idx, b, add * sizeof(T));
        } else {
            size_t i = 0;
            for (; b != e; ++b, ++i) data_[idx + i] = *b;
        }
        n_ += add;
    }

    bool operator==(const SmallVec& o) const {
        if (n_ != o.n_) return false;
        return n_ == 0 || std::memcmp(data_, o.data_, n_ * sizeof(T)) == 0;
    }
    bool operator!=(const SmallVec& o) const { return !(*this == o); }
    template <class A>
    bool operator==(const std::vector<T, A>& o) const {
        if (n_ != o.size()) return false;
        return n_ == 0 || std::memcmp(data_, o.data(), n_ * sizeof(T)) == 0;
    }
    template <class A>
    bool operator!=(const std::vector<T, A>& o) const { return !(*this == o); }
    operator std::vector<T>() const { return std::vector<T>(begin(), end()); }

private:
    T* inl() { return reinterpret_cast<T*>(inline_); }
    const T* inl() const { return reinterpret_cast<const T*>(inline_); }
    void release() {
        if (data_ != inl()) ::operator delete(data_);
    }
    void grow(size_t need) {
        size_t c = cap_ ? cap_ * 2 : N;
        if (c < need) c = need;
        T* p = static_cast<T*>(::operator new(c * sizeof(T)));
        if (n_) std::memcpy(p, data_, n_ * sizeof(T));
        release();
        data_ = p;
        cap_ = c;
    }
    void take(SmallVec& o) {
        if (o.data_ != o.inl()) {
            data_ = o.data_;
            n_ = o.n_;
            cap_ = o.cap_;
            o.data_ = o.inl();
            o.n_ = 0;
            o.cap_ = N;
        } else {
            assign(o.begin(), o.end());
            o.n_ = 0;
        }
    }

    size_t n_, cap_;
    T* data_;
    alignas(T) unsigned char inline_[sizeof(T) * N];
};

struct Message {
    uint16_t type = 0;
    bool has_pid = false;
    uint64_t pid = 0;
    SmallVec<uint32_t, 4> copy, move;           // handles
    SmallVec<PtrDesc, 4> ptrs;                  // X
    SmallVec<BufDesc, 4> send, recv, exch;      // A, B, W
    uint32_t recv_list_flags = 0;               // 0 none, 1 inline, 2 one buffer, n >= 3: n-2 buffers
    SmallVec<RecvDesc, 4> recv_list;            // entries present after the raw data (flags >= 2)
    // Raw section. After hipc_parse: `raw` is everything after the leading alignment pad up to the end of the raw words
    // (so it includes the trailing pad and the out-pointer size array), `pad_before` the leading pad size in bytes.
    // For hipc_build: `raw` is the payload (CMIF header + data) and `out_ptr_sizes` the u16 array; the pads are generated.
    // 256 bytes covers a CMIF header plus a short payload without a heap allocation.
    SmallVec<uint8_t, 256> raw;
    SmallVec<uint16_t, 8> out_ptr_sizes;
    uint32_t pad_before = 0;

    // Drops every field but keeps inline (and spilled) storage. parse() uses this instead of assigning a fresh message,
    // so a reused message does not construct another 1 KB of descriptor storage.
    void reset() {
        type = 0;
        has_pid = false;
        pid = 0;
        recv_list_flags = 0;
        pad_before = 0;
        copy.clear();
        move.clear();
        ptrs.clear();
        send.clear();
        recv.clear();
        exch.clear();
        recv_list.clear();
        raw.clear();
        out_ptr_sizes.clear();
    }
};

// Number of header words and flags helpers.
inline bool is_tipc(uint16_t type) { return type >= kTipcBase; }
inline bool has_aligned_raw(uint16_t type) { return type != kRelease && type < kTipcBase; }

// Parses a message of `nwords` words starting at `words` (the buffer start is assumed 16-byte aligned for the raw alignment rule).
// Returns false with a reason in *err on any malformed / truncated input; never reads outside [words, words + nwords).
bool parse(const uint32_t* words, size_t nwords, Message& out, std::string* err = nullptr);
// Serialises a message; returns the number of words written, or 0 when it does not fit in `cap_words` or has invalid fields
// (counts over the 4-bit limits, handle counts over 15, raw payload over the 10-bit size limit).
size_t build(const Message& m, uint32_t* out, size_t cap_words, std::string* err = nullptr);
// Size in words build() would produce, or 0 for an invalid message.
size_t built_size_words(const Message& m);

}  // namespace nxrt::hipc
