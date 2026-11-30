// Copyright (c) 2009-2010 Satoshi Nakamoto
// Copyright (c) 2009-2015 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "txdb.h"
#include "prunedblock.h"
#include "governance/governance-object.h"
#include "primitives/block.h"

#include "chainparams.h"
#include "hash.h"
#include "random.h"
#include "pow.h"
#include "uint256.h"
#include "util.h"
#include "ui_interface.h"
#include "init.h"

#include <stdint.h>
#include <algorithm>

#include <boost/thread.hpp>

static const char DB_COIN = 'C';
static const char DB_COINS = 'c';
static const char DB_BLOCK_FILES = 'f';
static const char DB_TXINDEX = 't';
static const char DB_ADDRESSINDEX = 'a';
static const char DB_ADDRESSUNSPENTINDEX = 'u';
static const char DB_TIMESTAMPINDEX = 's';
static const char DB_SPENTINDEX = 'p';
static const char DB_BLOCK_INDEX = 'b';

static const char DB_BEST_BLOCK = 'B';
static const char DB_HEAD_BLOCKS = 'H';
static const char DB_FLAG = 'F';
static const char DB_REINDEX_FLAG = 'R';
static const char DB_LAST_BLOCK = 'l';

namespace {

struct CoinEntry {
    COutPoint* outpoint;
    char key;
    CoinEntry(const COutPoint* ptr) : outpoint(const_cast<COutPoint*>(ptr)), key(DB_COIN)  {}

    template<typename Stream>
    void Serialize(Stream &s) const {
        s << key;
        s << outpoint->hash;
        s << VARINT(outpoint->n);
    }

    template<typename Stream>
    void Unserialize(Stream& s) {
        s >> key;
        s >> outpoint->hash;
        s >> VARINT(outpoint->n);
    }
};

}

CCoinsViewDB::CCoinsViewDB(size_t nCacheSize, bool fMemory, bool fWipe) : db(GetDataDir() / "chainstate", nCacheSize, fMemory, fWipe, true) 
{
}

bool CCoinsViewDB::GetCoin(const COutPoint &outpoint, Coin &coin) const {
    return db.Read(CoinEntry(&outpoint), coin);
}

bool CCoinsViewDB::HaveCoin(const COutPoint &outpoint) const {
    return db.Exists(CoinEntry(&outpoint));
}

uint256 CCoinsViewDB::GetBestBlock() const {
    uint256 hashBestChain;
    if (!db.Read(DB_BEST_BLOCK, hashBestChain))
        return uint256();
    return hashBestChain;
}

std::vector<uint256> CCoinsViewDB::GetHeadBlocks() const {
    std::vector<uint256> vhashHeadBlocks;
    if (!db.Read(DB_HEAD_BLOCKS, vhashHeadBlocks)) {
        return std::vector<uint256>();
    }
    return vhashHeadBlocks;
}

bool CCoinsViewDB::BatchWrite(CCoinsMap &mapCoins, const uint256 &hashBlock) {
    CDBBatch batch(db);
    size_t count = 0;
    size_t changed = 0;
    size_t batch_size = (size_t)gArgs.GetArg("-dbbatchsize", nDefaultDbBatchSize);
    int crash_simulate = gArgs.GetArg("-dbcrashratio", 0);
    assert(!hashBlock.IsNull());

    uint256 old_tip = GetBestBlock();
    if (old_tip.IsNull()) {
        // We may be in the middle of replaying.
        std::vector<uint256> old_heads = GetHeadBlocks();
        if (old_heads.size() == 2) {
            assert(old_heads[0] == hashBlock);
            old_tip = old_heads[1];
        }
    }

    // In the first batch, mark the database as being in the middle of a
    // transition from old_tip to hashBlock.
    // A vector is used for future extensibility, as we may want to support
    // interrupting after partial writes from multiple independent reorgs.
    batch.Erase(DB_BEST_BLOCK);
    batch.Write(DB_HEAD_BLOCKS, std::vector<uint256>{hashBlock, old_tip});

    for (CCoinsMap::iterator it = mapCoins.begin(); it != mapCoins.end();) {
        if (it->second.flags & CCoinsCacheEntry::DIRTY) {
            CoinEntry entry(&it->first);
            if (it->second.coin.IsSpent())
                batch.Erase(entry);
            else
                batch.Write(entry, it->second.coin);
            changed++;
        }
        count++;
        CCoinsMap::iterator itOld = it++;
        mapCoins.erase(itOld);
        if (batch.SizeEstimate() > batch_size) {
            LogPrint(BCLog::COINDB, "Writing partial batch of %.2f MiB\n", batch.SizeEstimate() * (1.0 / 1048576.0));
            db.WriteBatch(batch);
            batch.Clear();
            if (crash_simulate) {
                static FastRandomContext rng;
                if (rng.randrange(crash_simulate) == 0) {
                    LogPrintf("Simulating a crash. Goodbye.\n");
                    _Exit(0);
                }
            }
        }
    }

    // In the last batch, mark the database as consistent with hashBlock again.
    batch.Erase(DB_HEAD_BLOCKS);
    batch.Write(DB_BEST_BLOCK, hashBlock);

    LogPrint(BCLog::COINDB, "Writing final batch of %.2f MiB\n", batch.SizeEstimate() * (1.0 / 1048576.0));
    bool ret = db.WriteBatch(batch);
    LogPrint(BCLog::COINDB, "Committed %u changed transaction outputs (out of %u) to coin database...\n", (unsigned int)changed, (unsigned int)count);
    return ret;
}

size_t CCoinsViewDB::EstimateSize() const
{
    return db.EstimateSize(DB_COIN, (char)(DB_COIN+1));
}

CBlockTreeDB::CBlockTreeDB(size_t nCacheSize, bool fMemory, bool fWipe) : CDBWrapper(GetDataDir() / "blocks" / "index", nCacheSize, fMemory, fWipe) {
}

bool CBlockTreeDB::ReadBlockFileInfo(int nFile, CBlockFileInfo &info) {
    return Read(std::make_pair(DB_BLOCK_FILES, nFile), info);
}

bool CBlockTreeDB::WriteReindexing(bool fReindexing) {
    if (fReindexing)
        return Write(DB_REINDEX_FLAG, '1');
    else
        return Erase(DB_REINDEX_FLAG);
}

bool CBlockTreeDB::ReadReindexing(bool &fReindexing) {
    fReindexing = Exists(DB_REINDEX_FLAG);
    return true;
}

bool CBlockTreeDB::ReadLastBlockFile(int &nFile) {
    return Read(DB_LAST_BLOCK, nFile);
}

CCoinsViewCursor *CCoinsViewDB::Cursor() const
{
    CCoinsViewDBCursor *i = new CCoinsViewDBCursor(const_cast<CDBWrapper&>(db).NewIterator(), GetBestBlock());
    /* It seems that there are no "const iterators" for LevelDB.  Since we
       only need read operations on it, use a const-cast to get around
       that restriction.  */
    i->pcursor->Seek(DB_COIN);
    // Cache key of first record
    if (i->pcursor->Valid()) {
        CoinEntry entry(&i->keyTmp.second);
        i->pcursor->GetKey(entry);
        i->keyTmp.first = entry.key;
    } else {
        i->keyTmp.first = 0; // Make sure Valid() and GetKey() return false
    }
    return i;
}

bool CCoinsViewDBCursor::GetKey(COutPoint &key) const
{
    // Return cached key
    if (keyTmp.first == DB_COIN) {
        key = keyTmp.second;
        return true;
    }
    return false;
}

bool CCoinsViewDBCursor::GetValue(Coin &coin) const
{
    return pcursor->GetValue(coin);
}

unsigned int CCoinsViewDBCursor::GetValueSize() const
{
    return pcursor->GetValueSize();
}

bool CCoinsViewDBCursor::Valid() const
{
    return keyTmp.first == DB_COIN;
}

void CCoinsViewDBCursor::Next()
{
    pcursor->Next();
    CoinEntry entry(&keyTmp.second);
    if (!pcursor->Valid() || !pcursor->GetKey(entry)) {
        keyTmp.first = 0; // Invalidate cached key after last record so that Valid() and GetKey() return false
    } else {
        keyTmp.first = entry.key;
    }
}

bool CBlockTreeDB::WriteBatchSync(const std::vector<std::pair<int, const CBlockFileInfo*> >& fileInfo, int nLastFile, const std::vector<const CBlockIndex*>& blockinfo) {
    CDBBatch batch(*this);
    for (std::vector<std::pair<int, const CBlockFileInfo*> >::const_iterator it=fileInfo.begin(); it != fileInfo.end(); it++) {
        batch.Write(std::make_pair(DB_BLOCK_FILES, it->first), *it->second);
    }
    batch.Write(DB_LAST_BLOCK, nLastFile);
    for (std::vector<const CBlockIndex*>::const_iterator it=blockinfo.begin(); it != blockinfo.end(); it++) {
        batch.Write(std::make_pair(DB_BLOCK_INDEX, (*it)->GetBlockHash()), CDiskBlockIndex(*it));
    }
    return WriteBatch(batch, true);
}


bool CBlockTreeDB::GetKeyspaceUsage(std::map<std::string, KeyspaceUsage>& usage) const
{
    usage.clear();
    std::unique_ptr<CDBIterator> cursor(const_cast<CBlockTreeDB*>(this)->NewIterator());
    cursor->SeekToFirst();
    uint64_t scanned = 0;
    while (cursor->Valid()) {
        // Read the serialized key only. Never load or deserialize DB values.
        const CDataStream key = cursor->GetKey();
        std::string category = "other";
        if (!key.empty()) {
            if (key.size() == 33 && key[0] == DB_TXINDEX) category = "legacy_txindex";
            else if (key.size() == 33 && key[0] == DB_BLOCK_INDEX) category = "block_index";
            else {
                // String keys serialize as compact length followed by their bytes.
                const auto hasStringPrefix = [&](const std::string& prefix) {
                    return prefix.size() < 253 && key.size() >= prefix.size() + 1 &&
                           static_cast<unsigned char>(key[0]) == prefix.size() &&
                           std::equal(prefix.begin(), prefix.end(), key.begin() + 1);
                };
                if (hasStringPrefix("prunedempty")) category = "pruned_empty";
                else if (hasStringPrefix("prunedmetadata")) category = "pruned_metadata";
                else if (hasStringPrefix("govcollateral")) category = "governance_collateral";
                else if (key[0] == DB_ADDRESSINDEX) category = "address_index";
                else if (key[0] == DB_ADDRESSUNSPENTINDEX) category = "address_unspent_index";
                else if (key[0] == DB_TIMESTAMPINDEX) category = "timestamp_index";
                else if (key[0] == DB_SPENTINDEX) category = "spent_index";
            }
        }
        auto& entry = usage[category];
        ++entry.records;
        entry.serializedBytes += static_cast<uint64_t>(key.size()) + cursor->GetValueSize();
        cursor->Next();
        if ((++scanned & 8191) == 0 && ShutdownRequested()) return false;
    }
    return cursor->StatusOK();
}

// The legacy transaction index is never used when txindex=0. Pruned archive
// migrations must not retain millions of its now-unreachable records forever.
// A bounded, synchronous batch is atomic; after a crash, the next invocation
// seeks the first remaining 't' key and continues, requiring no fragile cursor.
bool CBlockTreeDB::CleanupLegacyTxIndex(uint64_t& removedRecords, uint64_t& removedBytes)
{
    removedRecords = 0;
    removedBytes = 0;
    static const size_t BATCH_KEYS = 4096;

    while (true) {
        if (ShutdownRequested()) return false;
        CDBBatch batch(*this);
        size_t count = 0;
        uint64_t bytes = 0;
        {
            // Release the iterator before writing to this LevelDB instance.
            std::unique_ptr<CDBIterator> cursor(NewIterator());
            cursor->Seek(std::make_pair(DB_TXINDEX, uint256()));
            while (cursor->Valid() && count < BATCH_KEYS) {
                CDataStream key = cursor->GetKey();
                if (key.empty() || key[0] != DB_TXINDEX) break;
                // A legacy txindex key is exactly one prefix byte and a hash.
                // Fail closed on unexpected keys rather than erasing other data.
                if (key.size() != 33) return false;
                std::pair<char, uint256> decoded;
                if (!cursor->GetKey(decoded) || decoded.first != DB_TXINDEX) return false;
                batch.Erase(decoded);
                bytes += static_cast<uint64_t>(key.size()) + cursor->GetValueSize();
                ++count;
                cursor->Next();
            }
            if (!cursor->StatusOK()) return false;
        }
        if (count == 0) return true;
        if (!WriteBatch(batch, true)) return false;
        removedRecords += count;
        removedBytes += bytes;
        if (removedRecords % (BATCH_KEYS * 64) == 0) {
            LogPrintf("Prune txindex cleanup: deleted %llu obsolete records\n",
                      static_cast<unsigned long long>(removedRecords));
        }
    }
}

bool CBlockTreeDB::HasTxIndex(const uint256& txid) {
    return Exists(std::make_pair(DB_TXINDEX, txid));
}

bool CBlockTreeDB::ReadTxIndex(const uint256 &txid, CDiskTxPos &pos) {
    return Read(std::make_pair(DB_TXINDEX, txid), pos);
}

bool CBlockTreeDB::WriteTxIndex(const std::vector<std::pair<uint256, CDiskTxPos> >&vect) {
    CDBBatch batch(*this);
    for (std::vector<std::pair<uint256,CDiskTxPos> >::const_iterator it=vect.begin(); it!=vect.end(); it++)
        batch.Write(std::make_pair(DB_TXINDEX, it->first), it->second);
    return WriteBatch(batch);
}

bool CBlockTreeDB::ReadSpentIndex(CSpentIndexKey &key, CSpentIndexValue &value) {
    return Read(std::make_pair(DB_SPENTINDEX, key), value);
}

bool CBlockTreeDB::UpdateSpentIndex(const std::vector<std::pair<CSpentIndexKey, CSpentIndexValue> >&vect) {
    CDBBatch batch(*this);
    for (std::vector<std::pair<CSpentIndexKey,CSpentIndexValue> >::const_iterator it=vect.begin(); it!=vect.end(); it++) {
        if (it->second.IsNull()) {
            batch.Erase(std::make_pair(DB_SPENTINDEX, it->first));
        } else {
            batch.Write(std::make_pair(DB_SPENTINDEX, it->first), it->second);
        }
    }
    return WriteBatch(batch);
}

bool CBlockTreeDB::UpdateAddressUnspentIndex(const std::vector<std::pair<CAddressUnspentKey, CAddressUnspentValue > >&vect) {
    CDBBatch batch(*this);
    for (std::vector<std::pair<CAddressUnspentKey, CAddressUnspentValue> >::const_iterator it=vect.begin(); it!=vect.end(); it++) {
        if (it->second.IsNull()) {
            batch.Erase(std::make_pair(DB_ADDRESSUNSPENTINDEX, it->first));
        } else {
            batch.Write(std::make_pair(DB_ADDRESSUNSPENTINDEX, it->first), it->second);
        }
    }
    return WriteBatch(batch);
}

bool CBlockTreeDB::ReadAddressUnspentIndex(uint160 addressHash, int type,
                                           std::vector<std::pair<CAddressUnspentKey, CAddressUnspentValue> > &unspentOutputs) {

    std::unique_ptr<CDBIterator> pcursor(NewIterator());

    pcursor->Seek(std::make_pair(DB_ADDRESSUNSPENTINDEX, CAddressIndexIteratorKey(type, addressHash)));

    while (pcursor->Valid()) {
        boost::this_thread::interruption_point();
        std::pair<char,CAddressUnspentKey> key;
        if (pcursor->GetKey(key) && key.first == DB_ADDRESSUNSPENTINDEX && key.second.hashBytes == addressHash) {
            CAddressUnspentValue nValue;
            if (pcursor->GetValue(nValue)) {
                unspentOutputs.push_back(std::make_pair(key.second, nValue));
                pcursor->Next();
            } else {
                return error("failed to get address unspent value");
            }
        } else {
            break;
        }
    }

    return true;
}

bool CBlockTreeDB::WriteAddressIndex(const std::vector<std::pair<CAddressIndexKey, CAmount > >&vect) {
    CDBBatch batch(*this);
    for (std::vector<std::pair<CAddressIndexKey, CAmount> >::const_iterator it=vect.begin(); it!=vect.end(); it++)
        batch.Write(std::make_pair(DB_ADDRESSINDEX, it->first), it->second);
    return WriteBatch(batch);
}

bool CBlockTreeDB::EraseAddressIndex(const std::vector<std::pair<CAddressIndexKey, CAmount > >&vect) {
    CDBBatch batch(*this);
    for (std::vector<std::pair<CAddressIndexKey, CAmount> >::const_iterator it=vect.begin(); it!=vect.end(); it++)
        batch.Erase(std::make_pair(DB_ADDRESSINDEX, it->first));
    return WriteBatch(batch);
}

bool CBlockTreeDB::ReadAddressIndex(uint160 addressHash, int type,
                                    std::vector<std::pair<CAddressIndexKey, CAmount> > &addressIndex,
                                    int start, int end) {

    std::unique_ptr<CDBIterator> pcursor(NewIterator());

    if (start > 0 && end > 0) {
        pcursor->Seek(std::make_pair(DB_ADDRESSINDEX, CAddressIndexIteratorHeightKey(type, addressHash, start)));
    } else {
        pcursor->Seek(std::make_pair(DB_ADDRESSINDEX, CAddressIndexIteratorKey(type, addressHash)));
    }

    while (pcursor->Valid()) {
        boost::this_thread::interruption_point();
        std::pair<char,CAddressIndexKey> key;
        if (pcursor->GetKey(key) && key.first == DB_ADDRESSINDEX && key.second.hashBytes == addressHash) {
            if (end > 0 && key.second.blockHeight > end) {
                break;
            }
            CAmount nValue;
            if (pcursor->GetValue(nValue)) {
                addressIndex.push_back(std::make_pair(key.second, nValue));
                pcursor->Next();
            } else {
                return error("failed to get address index value");
            }
        } else {
            break;
        }
    }

    return true;
}

bool CBlockTreeDB::WriteTimestampIndex(const CTimestampIndexKey &timestampIndex) {
    CDBBatch batch(*this);
    batch.Write(std::make_pair(DB_TIMESTAMPINDEX, timestampIndex), 0);
    return WriteBatch(batch);
}

bool CBlockTreeDB::ReadTimestampIndex(const unsigned int &high, const unsigned int &low, std::vector<uint256> &hashes) {

    std::unique_ptr<CDBIterator> pcursor(NewIterator());

    pcursor->Seek(std::make_pair(DB_TIMESTAMPINDEX, CTimestampIndexIteratorKey(low)));

    while (pcursor->Valid()) {
        boost::this_thread::interruption_point();
        std::pair<char, CTimestampIndexKey> key;
        if (pcursor->GetKey(key) && key.first == DB_TIMESTAMPINDEX && key.second.timestamp <= high) {
            hashes.push_back(key.second.blockHash);
            pcursor->Next();
        } else {
            break;
        }
    }

    return true;
}

bool CBlockTreeDB::WriteFlag(const std::string &name, bool fValue) {
    return Write(std::make_pair(DB_FLAG, name), fValue ? '1' : '0');
}

bool CBlockTreeDB::ReadFlag(const std::string &name, bool &fValue) {
    char ch;
    if (!Read(std::make_pair(DB_FLAG, name), ch))
        return false;
    fValue = ch == '1';
    return true;
}

bool CBlockTreeDB::LoadBlockIndexGuts(const Consensus::Params& consensusParams, std::function<CBlockIndex*(const uint256&)> insertBlockIndex)
{
    std::unique_ptr<CDBIterator> pcursor(NewIterator());

    pcursor->Seek(std::make_pair(DB_BLOCK_INDEX, uint256()));

    // Load mapBlockIndex
    while (pcursor->Valid()) {
        boost::this_thread::interruption_point();
        std::pair<char, uint256> key;
        if (pcursor->GetKey(key) && key.first == DB_BLOCK_INDEX) {
            CDiskBlockIndex diskindex;
            if (pcursor->GetValue(diskindex)) {
                // Construct block index object
                CBlockIndex* pindexNew = insertBlockIndex(diskindex.GetBlockHash());
                pindexNew->pprev          = insertBlockIndex(diskindex.hashPrev);
                pindexNew->nHeight        = diskindex.nHeight;
                pindexNew->nFile          = diskindex.nFile;
                pindexNew->nDataPos       = diskindex.nDataPos;
                pindexNew->nUndoPos       = diskindex.nUndoPos;
                pindexNew->nVersion       = diskindex.nVersion;
                pindexNew->hashMerkleRoot = diskindex.hashMerkleRoot;
                pindexNew->nTime          = diskindex.nTime;
                pindexNew->nBits          = diskindex.nBits;
                pindexNew->nNonce         = diskindex.nNonce;
                pindexNew->nStatus        = diskindex.nStatus;
                pindexNew->nTx            = diskindex.nTx;
                // TODO: replace this check with something faster
//                if (!CheckProofOfWork(pindexNew->GetBlockHash(), pindexNew->nBits, consensusParams))
//                    return error("%s: CheckProofOfWork failed: %s", __func__, pindexNew->ToString());

                pcursor->Next();
            } else {
                return error("%s: failed to read value", __func__);
            }
        } else {
            break;
        }
    }

    return true;
}

namespace {

//! Legacy class to deserialize pre-pertxout database entries without reindex.
class CCoins
{
public:
    //! whether transaction is a coinbase
    bool fCoinBase;

    //! unspent transaction outputs; spent outputs are .IsNull(); spent outputs at the end of the array are dropped
    std::vector<CTxOut> vout;

    //! at which height this transaction was included in the active block chain
    int nHeight;

    //! empty constructor
    CCoins() : fCoinBase(false), vout(0), nHeight(0) { }

    template<typename Stream>
    void Unserialize(Stream &s) {
        unsigned int nCode = 0;
        // version
        int nVersionDummy;
        ::Unserialize(s, VARINT(nVersionDummy));
        // header code
        ::Unserialize(s, VARINT(nCode));
        fCoinBase = nCode & 1;
        std::vector<bool> vAvail(2, false);
        vAvail[0] = (nCode & 2) != 0;
        vAvail[1] = (nCode & 4) != 0;
        unsigned int nMaskCode = (nCode / 8) + ((nCode & 6) != 0 ? 0 : 1);
        // spentness bitmask
        while (nMaskCode > 0) {
            unsigned char chAvail = 0;
            ::Unserialize(s, chAvail);
            for (unsigned int p = 0; p < 8; p++) {
                bool f = (chAvail & (1 << p)) != 0;
                vAvail.push_back(f);
            }
            if (chAvail != 0)
                nMaskCode--;
        }
        // txouts themself
        vout.assign(vAvail.size(), CTxOut());
        for (unsigned int i = 0; i < vAvail.size(); i++) {
            if (vAvail[i])
                ::Unserialize(s, REF(CTxOutCompressor(vout[i])));
        }
        // coinbase height
        ::Unserialize(s, VARINT(nHeight));
    }
};

}

/** Upgrade the database from older formats.
 *
 * Currently implemented: from the per-tx utxo model (0.8..0.14.x) to per-txout.
 */
bool CCoinsViewDB::Upgrade() {
    std::unique_ptr<CDBIterator> pcursor(db.NewIterator());
    pcursor->Seek(std::make_pair(DB_COINS, uint256()));
    if (!pcursor->Valid()) {
        return true;
    }

    int64_t count = 0;
    LogPrintf("Upgrading utxo-set database...\n");
    LogPrintf("[0%%]...");
    size_t batch_size = 1 << 24;
    CDBBatch batch(db);
    uiInterface.SetProgressBreakAction(StartShutdown);
    int reportDone = 0;
    std::pair<unsigned char, uint256> key;
    std::pair<unsigned char, uint256> prev_key = {DB_COINS, uint256()};
    while (pcursor->Valid()) {
        boost::this_thread::interruption_point();
        if (ShutdownRequested()) {
            break;
        }
        if (pcursor->GetKey(key) && key.first == DB_COINS) {
            if (count++ % 256 == 0) {
                uint32_t high = 0x100 * *key.second.begin() + *(key.second.begin() + 1);
                int percentageDone = (int)(high * 100.0 / 65536.0 + 0.5);
                uiInterface.ShowProgress(_("Upgrading UTXO database") + "\n"+ _("(press q to shutdown and continue later)") + "\n", percentageDone);
                if (reportDone < percentageDone/10) {
                    // report max. every 10% step
                    LogPrintf("[%d%%]...", percentageDone);
                    reportDone = percentageDone/10;
                }
            }
            CCoins old_coins;
            if (!pcursor->GetValue(old_coins)) {
                return error("%s: cannot parse CCoins record", __func__);
            }
            COutPoint outpoint(key.second, 0);
            for (size_t i = 0; i < old_coins.vout.size(); ++i) {
                if (!old_coins.vout[i].IsNull() && !old_coins.vout[i].scriptPubKey.IsUnspendable()) {
                    Coin newcoin(std::move(old_coins.vout[i]), old_coins.nHeight, old_coins.fCoinBase);
                    outpoint.n = i;
                    CoinEntry entry(&outpoint);
                    batch.Write(entry, newcoin);
                }
            }
            batch.Erase(key);
            if (batch.SizeEstimate() > batch_size) {
                db.WriteBatch(batch);
                batch.Clear();
                db.CompactRange(prev_key, key);
                prev_key = key;
            }
            pcursor->Next();
        } else {
            break;
        }
    }
    db.WriteBatch(batch);
    db.CompactRange({DB_COINS, uint256()}, key);
    uiInterface.SetProgressBreakAction(std::function<void(void)>());
    LogPrintf("[%s].\n", ShutdownRequested() ? "CANCELLED" : "DONE");
    return !ShutdownRequested();
}

// Retain only locally validated burn transactions, independently of block files.
// Entries from disconnected blocks are harmless: readers require active-chain membership.
bool CBlockTreeDB::WriteGovernanceCollateral(const CBlock& block)
{
    CDBBatch batch(*this);
    bool found = false;
    for (const auto& tx : block.vtx) {
        for (const auto& out : tx->vout) {
            if (out.nValue >= GOVERNANCE_PROPOSAL_FEE_TX && out.scriptPubKey.size() == 34 &&
                out.scriptPubKey[0] == OP_RETURN && out.scriptPubKey[1] == 32) {
                batch.Write(std::make_pair(std::string("govcollateral"), tx->GetHash()),
                            std::make_pair(tx, block.GetHash()));
                found = true;
                break;
            }
        }
    }
    return !found || WriteBatch(batch, true);
}

bool CBlockTreeDB::ReadGovernanceCollateral(const uint256& txid, CTransactionRef& tx, uint256& blockHash)
{
    std::pair<CTransactionRef, uint256> record;
    if (!Read(std::make_pair(std::string("govcollateral"), txid), record) ||
        !record.first || record.first->GetHash() != txid) return false;
    tx = record.first;
    blockHash = record.second;
    return true;
}

// Build the same Merkle-verified evidence for normal block connection and
// historical archive migration, without altering its serialized DB format.
static bool BuildPrunedBlockMetadata(const CBlock& block, CPrunedBlockMetadata& data)
{
    if (block.vtx.empty()) return false;
    data.coinbase = block.vtx[0];
    std::vector<uint256> hashes;
    std::vector<bool> coinbaseMatch(block.vtx.size(), false), commitmentMatch(block.vtx.size(), false);
    coinbaseMatch[0] = commitmentMatch[0] = true;
    for (size_t i = 0; i < block.vtx.size(); ++i) {
        hashes.push_back(block.vtx[i]->GetHash());
        if (i && block.vtx[i]->nType == TRANSACTION_QUORUM_COMMITMENT) {
            commitmentMatch[i] = true;
            data.commitments.push_back(block.vtx[i]);
        }
    }
    data.coinbaseProof = CPartialMerkleTree(hashes, coinbaseMatch);
    data.commitmentProof = CPartialMerkleTree(hashes, commitmentMatch);
    return data.Verify(block.hashMerkleRoot);
}

bool CBlockTreeDB::WritePrunedBlockMetadata(const CBlock& block)
{
    CPrunedBlockMetadata data;
    if (!BuildPrunedBlockMetadata(block, data)) return false;
    // No quorum transactions: retain a compact locally-validated Merkle-root
    // binding rather than the full coinbase and two redundant partial proofs.
    if (data.commitments.empty())
        return Write(std::make_pair(std::string("prunedempty"), block.GetHash()), block.hashMerkleRoot, true);
    return Write(std::make_pair(std::string("prunedmetadata"), block.GetHash()), data, true);
}

// The checkpoint is committed in the same LevelDB transaction as the evidence
// it covers. A crash can replay at most one batch, without ever skipping records.
bool CBlockTreeDB::WritePrunedEvidenceBatch(const std::vector<CBlock>& blocks, int height, const uint256& hash)
{
    if (blocks.empty() || height < 1 || hash.IsNull() || blocks.back().GetHash() != hash) return false;
    CDBBatch batch(*this);
    for (const CBlock& block : blocks) {
        CPrunedBlockMetadata data;
        if (!BuildPrunedBlockMetadata(block, data)) return false;
        if (data.commitments.empty())
            batch.Write(std::make_pair(std::string("prunedempty"), block.GetHash()), block.hashMerkleRoot);
        else
            batch.Write(std::make_pair(std::string("prunedmetadata"), block.GetHash()), data);
        for (const auto& tx : block.vtx) {
            for (const auto& out : tx->vout) {
                if (out.nValue >= GOVERNANCE_PROPOSAL_FEE_TX && out.scriptPubKey.size() == 34 &&
                    out.scriptPubKey[0] == OP_RETURN && out.scriptPubKey[1] == 32) {
                    batch.Write(std::make_pair(std::string("govcollateral"), tx->GetHash()),
                                std::make_pair(tx, block.GetHash()));
                    break;
                }
            }
        }
    }
    batch.Write(std::string("pruned-evidence-checkpoint-v2"), std::make_pair(height, hash));
    return WriteBatch(batch, true);
}

bool CBlockTreeDB::ReadPrunedEvidenceCheckpoint(int& height, uint256& hash)
{
    std::pair<int, uint256> record;
    if (!Read(std::string("pruned-evidence-checkpoint-v2"), record)) return false;
    height = record.first;
    hash = record.second;
    return true;
}

bool CBlockTreeDB::ReadPrunedBlockMetadata(const uint256& hash, const uint256& root, CPrunedBlockMetadata& data)
{
    return Read(std::make_pair(std::string("prunedmetadata"), hash), data) && data.Verify(root);
}

// This is a *locally validated* negative commitment record, not a standalone
// cryptographic proof that an arbitrary unvalidated block lacks commitments.
// Full positive commitments still require Merkle-verified legacy evidence.
bool CBlockTreeDB::ReadPrunedQuorumCommitments(const uint256& hash, const uint256& root,
                                               std::vector<CTransactionRef>& commitments)
{
    commitments.clear();
    CPrunedBlockMetadata old;
    if (ReadPrunedBlockMetadata(hash, root, old)) {
        commitments = old.commitments;
        return true;
    }
    // A present but corrupt legacy record must never be bypassed by an empty marker.
    if (Exists(std::make_pair(std::string("prunedmetadata"), hash))) return false;
    uint256 retainedRoot;
    if (!Read(std::make_pair(std::string("prunedempty"), hash), retainedRoot))
        return false;
    return retainedRoot == root;
}

// Opt-in database-only compaction: no old blocks are loaded or deleted.
// The compact negative record and legacy deletion share a single atomic batch.
bool CBlockTreeDB::CompactLegacyPrunedEvidenceBatch(
    const std::vector<std::pair<uint256, uint256>>& blocks, int height, const uint256& hash)
{
    if (blocks.empty() || height < 1 || blocks.back().first != hash) return false;
    CDBBatch batch(*this);
    for (const auto& entry : blocks) {
        const auto oldKey = std::make_pair(std::string("prunedmetadata"), entry.first);
        CPrunedBlockMetadata old;
        if (Read(oldKey, old)) {
            if (!old.Verify(entry.second)) return false;
            if (old.commitments.empty()) {
                batch.Write(std::make_pair(std::string("prunedempty"), entry.first), entry.second);
                batch.Erase(oldKey);
            }
        } else {
            // Old evidence absent: require a matching compact record.
            // A corrupt legacy record is not interchangeable with absence.
            if (Exists(oldKey)) return false;
            uint256 root;
            if (!Read(std::make_pair(std::string("prunedempty"), entry.first), root) ||
                root != entry.second) return false;
        }
    }
    batch.Write(std::string("pruned-evidence-compact-checkpoint-v1"), std::make_pair(height, hash));
    return WriteBatch(batch, true);
}

bool CBlockTreeDB::ReadPrunedEvidenceCompactionCheckpoint(int& height, uint256& hash)
{
    std::pair<int, uint256> record;
    if (!Read(std::string("pruned-evidence-compact-checkpoint-v1"), record)) return false;
    height = record.first;
    hash = record.second;
    return true;
}
