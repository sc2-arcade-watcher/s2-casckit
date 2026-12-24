// SPDX-License-Identifier: BSD-3-Clause
#include <catch2/catch_test_macros.hpp>

#include "blob_check.h"
#include "fixtures.h"

using casckit::blobDefect;

TEST_CASE("blobDefect accepts intact blobs") {
    const Blob chunked = makeBlob({"first", "second"});
    CHECK(blobDefect(chunked.eKey, chunked.bytes) == "");
    CHECK(blobDefect(chunked.eKey, chunked.bytes, chunked.bytes.size()) == "");
    const Blob plain = makePlainBlob("all in one");
    CHECK(blobDefect(plain.eKey, plain.bytes) == "");
}

TEST_CASE("blobDefect notices a change of any byte") {
    for (const Blob& blob : {makeBlob({"first", "second"}), makePlainBlob("all in one")}) {
        for (std::size_t i = 0; i < blob.bytes.size(); ++i) {
            Bytes changed = blob.bytes;
            changed[i] ^= 1;
            INFO("byte " << i);
            CHECK(blobDefect(blob.eKey, changed) != "");
        }
    }
}

TEST_CASE("blobDefect notices missing and extra bytes") {
    for (const Blob& blob : {makeBlob({"first", "second"}), makePlainBlob("all in one")}) {
        for (std::size_t size = 0; size < blob.bytes.size(); ++size) {
            INFO("size " << size);
            CHECK(blobDefect(blob.eKey, std::span(blob.bytes).first(size)) != "");
        }
        Bytes longer = blob.bytes;
        longer.push_back(0);
        CHECK(blobDefect(blob.eKey, longer) != "");
    }
}

TEST_CASE("blobDefect checks the size and the key") {
    const Blob blob = makeBlob({"text"});
    CHECK(blobDefect(blob.eKey, blob.bytes, blob.bytes.size() + 1) != "");
    CHECK(blobDefect(keyNumber(1), blob.bytes) == "its header does not match its key");
}

TEST_CASE("blobDefect refuses a header that matches its key but makes no sense") {
    const auto defect = [](Bytes bytes, std::size_t headerSize) {
        return blobDefect(casckit::md5(std::span(bytes).first(headerSize)), bytes);
    };
    Bytes noChunks = bytesOf("BLTE");
    appendBE(noChunks, 12, 4);
    appendBE(noChunks, 0x0f000000, 4);
    CHECK(defect(noChunks, 12) == "its header is damaged");

    Bytes wrongCount = makeBlob({"text"}).bytes;
    wrongCount[11] = 2;
    CHECK(defect(wrongCount, 36) == "its header is damaged");

    Bytes hugeChunk = makeBlob({"text"}).bytes;
    hugeChunk[12] = 0xff;
    CHECK(defect(hugeChunk, 36) == "it ends inside chunk 0");
}
