/*! @file */
//一時的なメモリブロックをローテーションして使いまわすためのモノ
//Getで取得したメモリブロックは、「ある程度の期間」上書きされないことが保障される。
//その「期間」とは、Getを呼んでから再度CHAIN_COUNT回、Getを呼び出すまでの間である。
//取得したメモリブロックはCRecycledBufferの管理下にあるため、解放してはいけない。
/*
	Copyright (C) 2008, kobake
	Copyright (C) 2018-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#ifndef SAKURA_CRECYCLEDBUFFER_874E819F_4E31_4431_B5A6_F4BA89FB963E_H_
#define SAKURA_CRECYCLEDBUFFER_874E819F_4E31_4431_B5A6_F4BA89FB963E_H_
#pragma once

#include <array>
#include <limits>
#include <memory>
#include <new>

class CRecycledBuffer{
//コンフィグ
private:
	static const int BLOCK_SIZE  = 1024; //ブロックサイズ。バイト単位。
	static const int CHAIN_COUNT = 64;   //再利用可能なブロック数。

//コンストラクタ・デストラクタ
public:
	CRecycledBuffer() = default;

//インターフェース
public:
	//!一時的に確保されたメモリブロックを取得。このメモリブロックを解放してはいけない。
	template <class T>
	T* GetBuffer(
		size_t* nCount //!< [out] 領域の要素数を受け取る。T単位。
	)
	{
		if (nCount) *nCount = GetMaxCount<T>();
		m_current = (m_current+1) % CHAIN_COUNT;
		return reinterpret_cast<T*>(m_buf[m_current]);
	}

	//!領域の要素数を取得。T単位
	template <class T>
	static constexpr size_t GetMaxCount() noexcept
	{
		return BLOCK_SIZE/sizeof(T);
	}

//メンバ変数
private:
	BYTE m_buf[CHAIN_COUNT][BLOCK_SIZE]{};
	int  m_current = 0;
};

class CRecycledBufferDynamic{
	using Me = CRecycledBufferDynamic;

	static const int CHAIN_COUNT = 64;   //再利用可能なブロック数。

//コンストラクタ・デストラクタ
public:
	CRecycledBufferDynamic() = default;
	CRecycledBufferDynamic(const Me&) = delete;
	Me& operator = (const Me&) = delete;
	CRecycledBufferDynamic(Me&&) noexcept = delete;
	Me& operator = (Me&&) noexcept = delete;

//インターフェース
public:
	//!一時的に確保されたメモリブロックを取得。このメモリブロックを解放してはいけない。
	template <class T>
	T* GetBuffer(
		size_t nCount //!< [in] 確保する要素数。T単位。
	)
	{
		if (nCount > (std::numeric_limits<size_t>::max)() / sizeof(T)) {
			throw std::bad_array_new_length{};
		}

		// 確保に成功した場合だけ次のブロックを置き換える。
		auto buffer = std::make_unique_for_overwrite<BYTE[]>(nCount * sizeof(T));
		m_current = (m_current + 1) % CHAIN_COUNT;
		m_buf[m_current] = std::move(buffer);
		return reinterpret_cast<T*>(m_buf[m_current].get());
	}

private:
	std::array<std::unique_ptr<BYTE[]>, CHAIN_COUNT> m_buf;
	size_t m_current = 0;
};
#endif /* SAKURA_CRECYCLEDBUFFER_874E819F_4E31_4431_B5A6_F4BA89FB963E_H_ */
