#pragma once

#include <QByteArray>

namespace k03 {

// Generated with 7-Zip 26.00 x64 (-t7z -mtm=off -mtc=off -mta=off -r).
// All archives contain ComicInfo.xml (Seven, Leaf, 2 pages) and 24x32 PNGs
// in archive order Глава/10.png (blue), Глава/2.png (red). Password: K03sample.

// -m0=LZMA2 -ms=on (single solid block)
inline const QByteArray sevenSolid = QByteArray::fromBase64(
    "N3q8ryccAAT6pFhWgwEAAAAAAAAiAAAAAAAAAB7vnETgAawBBF0AHhDJ5tNy/07OoaACEwz59lAM7ky0LwJonXM3EabRLLPH"
    "hG2IX6d/VovJo2qX/ECBzkU1VykbT0GbpemVZPpAod3D0ccclqXznzmlOvvwZjCUN08AC3a3dV3bWK8c5zdLal2sj29Ju/nd"
    "d9ELXeVaB9SjHhvCYVSvQGT6rwigGprBh34MWCLUXFX6yFmxNq5N9tJoP9xpBfzvR1gX4AEuT6ss3YkIEXOmXVRnWqhFLwne"
    "ogJPFrQzaKJwOghSxb2UHH/jyLm/PZvWose1jIaiZS3qSFTI/Krr691b79Rrn6Yu7Ke0L5VksXG5ddUSGgd1VaFewccAhO/q"
    "75RoRhkH/6gesyAAAACBMweuD9U4FeQ5xmbajfPzA6PQj9FrkAVQKlNtKH30hxbp6CEIQQItkL66FgsxAk7zmZ1qmSMYWVLj"
    "7h4E/uy3aB33k1zbeuNT8ruBFT/QmODvOO3vB6Ol9wuCtz6GS/NV5NnCCULdliOWYLflNMACsbuinoAXBoEMAQl3AAcLAQAB"
    "IwMBAQVdABAAAAyAogoB0koaxQAA");

// -m0=LZMA2 -pK03sample -mhe=off
inline const QByteArray sevenEncrypted = QByteArray::fromBase64(
    "N3q8ryccAASgvFZdnQEAAAAAAAAjAAAAAAAAAE/ByyvSABjCZzeiyRVOSwrG0Q9URgcTpIymmh8GOKr6N4f4NUnbQBXwQiWr"
    "Tz8YabDOuYR3yHGZEuzwhM7nyKw684yzZfG0CzQHvRqB6eac9Tvy0dkP9WC5aIjvk4N5HllIiYY60HyLGaoB8wTXgCArbalD"
    "WsWlPGZBsC0fA0C8ElqUgaJjCrTFjMja8iNiFbnV0LqSt40WHjxWKJyMzvpRKXCQ8QmZO+QChW7FKsCxYQxDt/hddzfcRmsq"
    "V/j2/4UG5N92lUbcEWF/HTE9jbl07IlpjX9paeyanzegpIN1B2tae5oMV9zBCIccC45jW92mra//K4xl4v2RFoV2XAuWqYQT"
    "zYyjnLpkG+sC+U/9BD1bYAAAgTMHrg/VOCyVOcZglwXu98lLLyTJn9Mx5p+2Ics0mIeXkJ+8xNA5ar5zfxmUszXns5pJgWNr"
    "qCpUtlz+gpb9LmwWXmUQvccsKYudLm8r/c23fwBTXbOkB+Hpr9UgBteB/ODYgLcm19nXiOOGFDFdDpYPQGWn36WU829hTnZQ"
    "3zWzjJdgoDCS082AABcGgRABCYCNAAcLAQABIwMBAQVdABAAAAyAsgoB03cisgAA");

// -m0=LZMA2 -pK03sample -mhe=on
inline const QByteArray sevenHidden = QByteArray::fromBase64(
    "N3q8ryccAAR90Q+IoAEAAAAAAAA/AAAAAAAAAFzTV7G9grgC0jYWLv37Zir6W1vRMVinUXxw8qQ7PsZLLOXa8BBkhENCi8VT"
    "uXpfmuJkd6KcwzIUBvj6C6/dCcHFIZLWUO6fX7gY+wm3LMaVKfg6vrM/B4uQEWCNbD2mMWheV3H23OLRW5deIFoRWdYxwrK8"
    "y3WMmZVUueV6xcRjLN2n9XmwLKzvEVFQZZ3YgZcVIPHypmmAcuSGKp7+YkTH3iutlGlmWeWE/jPSeizsoS8Vt2LtadOBQQcE"
    "NYEkaKwLNxuw03rTdWx75axtKRlwUQz576uZsvw5jFyiVebgBIXIm40WN/aQPcgEkmU0Y4SzgNnvl22LGGt0KHbzBcL7R3XB"
    "hYHxsaC2/wlDC9hdWEM7lbEf/7pIwxvxRcmQjUDma0jO9m1J4jX6P31386jYyvGiqpxo1jgFqPfpmfL2Rp/tjaMmFzowSnbB"
    "ViBh4mfTasuVhEKEyldU/RRBsFCHxl6omSd19iHwHUgA2GMuEvrn/OU/U08VazMhudGbQ0nHbttrXUPM/f3NMhuIgKp2rT7v"
    "quL6XDMHfGqwx55kUpJxmhcGgRABCYCQAAcLAQACJAbxBwESUw+aLOwO1CvVEpLnsyJmLCVZIwMBAQVdABAAAAEADICMgLIK"
    "AU51248AAA==");

// -m0=Copy -ms=off
inline const QByteArray sevenCopy = QByteArray::fromBase64(
    "N3q8ryccAAQA9YvNHgIAAAAAAAAiAAAAAAAAAHcb/3c8Q29taWNJbmZvPjxTZXJpZXM+U2V2ZW48L1Nlcmllcz48VGl0bGU+"
    "TGVhZjwvVGl0bGU+PFBhZ2VDb3VudD4yPC9QYWdlQ291bnQ+PC9Db21pY0luZm8+iVBORw0KGgoAAAANSUhEUgAAABgAAAAg"
    "CAYAAAAIXrg4AAAAAXNSR0IArs4c6QAAAARnQU1BAACxjwv8YQUAAAAJcEhZcwAADsMAAA7DAcdvqGQAAABOSURBVEhLtcgh"
    "AQAwDASx92+6E3A0AyHZdvdXQktoCS2hJbSEltASWkJLaAktoSW0hJbQElpCS2gJLaEltISW0BJaQktoCS2hJbSElrAe0Vn6"
    "TGJQEIwAAAAASUVORK5CYIKJUE5HDQoaCgAAAA1JSERSAAAAGAAAACAIBgAAAAheuDgAAAABc1JHQgCuzhzpAAAABGdBTUEA"
    "ALGPC/xhBQAAAAlwSFlzAAAOwwAADsMBx2+oZAAAADFJREFUSEvtzSECAAAIg8D9/9OzWyjaCFcopEk/ZYdrDpAD5AA5QA6Q"
    "A+QAOUAOkAM0y7P6TP1CsuAAAAAASUVORK5CYIIAAIEzB65PozcSmvxmklMFtY9n0ZwQpmKCKSPyJeG2y7HOBfPK1RUEoJOz"
    "LWEJoWd/D/4/zCno1isDZh+fkhQ0bqVB10WL0P9Me1DwYPFUvLQTxj6IJDCNwbLQPm5VdNk74WLPisOCQbqnxD9B9WNSYBcG"
    "ga0BCXEABwsBAAEjAwEBBV0AEAAADICiCgGfoUnYAAA=");

}  // namespace k03
