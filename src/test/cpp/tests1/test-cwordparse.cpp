/*! @file */
/*
	Copyright (C) 2021-2022, Sakura Editor Organization

	SPDX-License-Identifier: Zlib
*/
#include "pch.h"
#include "parse/CWordParse.h"
#include "parse/DetectIndentationStyle.h"

#include <cstring>
#include <iostream>
#include <sstream>
#include <string_view>
#include "charset/charcode.h"
#include "mem/CNativeW.h"

std::ostream& operator<<(std::ostream& os, ECharKind kind)
{
	static const char* s[] = {"CK_NUL", "CK_TAB", "CK_CR", "CK_LF", "CK_CTR", "CK_SPACE",
	   	"CK_CSYM", "CK_KATA", "CK_LATIN", "CK_UDEF", "CK_ETC", "CK_ZEN_SPACE",
	   	"CK_ZEN_NOBASU", "CK_ZEN_DAKU", "CK_ZEN_CSYM", "CK_ZEN_KIGO", "CK_HIRA",
	   	"CK_ZEN_KATA", "CK_GREEK", "CK_ZEN_ROS", "CK_ZEN_SKIGO", "CK_ZEN_ETC"};
	return os << s[kind];
}

namespace parse {

TEST(WordParse, CountsLeadingSeparatorsAndStopsAtTheSuppliedBoundary)
{
	wchar_t text[] = L",\t単語末,次";
	wchar_t* begin = nullptr;
	int length = -1;
	// End the span before the last character of a longer token.
	EXPECT_EQ(4, CWordParse::GetWord(text, 4, L",\t", &begin, &length));
	EXPECT_EQ(text + 2, begin);
	EXPECT_EQ(2, length);
	EXPECT_EQ(5, CWordParse::GetWord(text, 7, L",\t", &begin, &length));
	EXPECT_EQ(text + 2, begin);
	EXPECT_EQ(3, length);
	EXPECT_EQ(2, CWordParse::GetWord(text, 2, L",\t", &begin, &length));
	EXPECT_EQ(text + 2, begin);
	EXPECT_EQ(0, length);
	EXPECT_EQ(0, CWordParse::GetWord(text, 0, L",\t", &begin, &length));
	EXPECT_EQ(text + 0, begin);
	EXPECT_EQ(0, length);
}

TEST(IsURL, HttpProtocol)
{
	const auto result = IsURL(L"http://example.com");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(18)));
}

TEST(IsURL, HttpsProtocol)
{
	const auto result = IsURL(L"https://example.com");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(19)));
}

TEST(IsURL, FtpProtocol)
{
	const auto result = IsURL(L"ftp://ftp.example.com/path");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(26)));
}

TEST(IsURL, FileProtocol)
{
	const auto result = IsURL(L"file:///path/to/file.txt");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(24)));
}

TEST(IsURL, TtpProtocol)
{
	const auto result = IsURL(L"ttp://example.com");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(17)));
}

TEST(IsURL, TpProtocol)
{
	const auto result = IsURL(L"tp://example.com");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(16)));
}

TEST(IsURL, MailtoProtocol)
{
	const auto result = IsURL(L"mailto:test@example.com");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(23)));	// 7 (mailto:) + 16 (user@example.com) = 23
}

TEST(IsURL, MailtoProtocolWithBadAddress)
{
	const auto result = IsURL(L"mailto:admin@localhost");
	EXPECT_FALSE(result);
}

TEST(IsURL, MailAddressOnly)
{
	const auto result = IsURL(L"user@example.com");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(16)));
}

TEST(IsURL, UrlWithPath)
{
	const auto result = IsURL(L"https://example.com/path/to/page.html");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(37)));
}

TEST(IsURL, UrlWithQuery)
{
	const auto result = IsURL(L"http://example.com?key=value&other=data");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(39)));
}

TEST(IsURL, UrlWithFragment)
{
	const auto result = IsURL(L"http://example.com/page#section");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(31)));
}

TEST(IsURL, UrlWithPort)
{
	const auto result = IsURL(L"http://example.com:8080/path");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(28)));
}

TEST(IsURL, UrlInText)
{
	std::wstring_view text = L"Check this: http://example.com for more info";
	const auto result = IsURL(text, 12);
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(18)));
}

TEST(IsURL, NotUrl_NoProtocol)
{
	const auto result = IsURL(L"example.com");
	EXPECT_FALSE(result);
}

TEST(IsURL, NotUrl_JustText)
{
	const auto result = IsURL(L"hello world");
	EXPECT_FALSE(result);
}

TEST(IsURL, NotUrl_IncompleteProtocol)
{
	const auto result = IsURL(L"http://");
	EXPECT_FALSE(result);
}

TEST(IsURL, NotUrl_InvalidMailAddress)
{
	const auto result = IsURL(L"@example.com");
	EXPECT_FALSE(result);
}

TEST(IsURL, MailAddressWithSymbols)
{
	const auto result = IsURL(L"user.name+tag@example.co.jp");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(27)));
}

TEST(IsURL, UrlStopsAtSpace)
{
	const auto result = IsURL(L"http://example.com more text");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(18)));
}

TEST(IsURL, UrlStopsAtParenthesis)
{
	const auto result = IsURL(L"(http://example.com)", 1);
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(18)));
}

TEST(IsURL, GopherProtocol)
{
	const auto result = IsURL(L"gopher://gopher.example.com");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(27)));
}

TEST(IsURL, NewsProtocol)
{
	const auto result = IsURL(L"news:comp.lang.c++");
	EXPECT_TRUE(result);
	EXPECT_THAT(result.matched, ::testing::SizeIs(Eq(18)));
}

ECharKind WhatKindOfChar(wchar_t ch)
{
	return CWordParse::WhatKindOfChar(&ch, 1, 0);
}

void ExpectEqualForEachChars(ECharKind kind, std::wstring_view s)
{
	for (wchar_t ch : s) {
		EXPECT_EQ(kind, WhatKindOfChar(ch));
	}
}

TEST(WhatKindOfChar, Null)
{
	EXPECT_EQ(CK_NULL, CWordParse::WhatKindOfChar(L"", 0, 0));
}

TEST(WhatKindOfChar, AsciiChars)
{
	ExpectEqualForEachChars(CK_CTRL, L"\x01\x02\x03\x04\x05\x06\x07\x08\x0b\x0c\x0e\x0f\x10\x11\x12\x13\x14\x15\x16\x17\x18\x19\x1a\x1b\x1c\x1d\x1e\x1f\x7f");
	EXPECT_EQ(CK_TAB, WhatKindOfChar(L'\t'));
	EXPECT_EQ(CK_LF, WhatKindOfChar(L'\n'));
	EXPECT_EQ(CK_CR, WhatKindOfChar(L'\r'));
	EXPECT_EQ(CK_SPACE, WhatKindOfChar(L' '));
	ExpectEqualForEachChars(CK_ETC, L"!\"%&'()*+,-./:;<=>?[]^`{|}~");
	ExpectEqualForEachChars(CK_UDEF, L"#$@\\");
	ExpectEqualForEachChars(CK_CSYM, L"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ_abcdefghijklmnopqrstuvwxyz");
}

TEST(WhatKindOfChar, HankakuKana)
{
	ExpectEqualForEachChars(CK_KATA, L"｡｢｣､･ｦｧｨｩｪｫｬｭｮｯｰｱｲｳｴｵｶｷｸｹｺｻｼｽｾｿﾀﾁﾂﾃﾄﾅﾆﾇﾈﾉﾊﾋﾌﾍﾎﾏﾐﾑﾒﾓﾔﾕﾖﾗﾘﾙﾚﾛﾜﾝﾞﾟ");
}

TEST(WhatKindOfChar, Latin1)
{
	ExpectEqualForEachChars(CK_LATIN, L"ÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏÐÑÒÓÔÕÖØÙÚÛÜÝÞßàáâãäåæçèéêëìíîïðñòóôõöøùúûüýþÿĀāĂăĄąĆćĈĉĊċČčĎďĐđĒēĔĕĖėĘęĚěĜĝĞğĠġĢģĤĥĦħĨĩĪīĬĭĮįİıĲĳĴĵĶķĸĹĺĻļĽľĿŀŁłŃńŅņŇňŉŊŋŌōŎŏŐőŒœŔŕŖŗŘřŚśŜŝŞşŠšŢţŤťŦŧŨũŪūŬŭŮůŰűŲųŴŵŶŷŸŹźŻżŽžſ");
}

TEST(WhatKindOfChar, ZenkakuSpace)
{
	EXPECT_EQ(CK_ZEN_SPACE, WhatKindOfChar(L'　'));
}

TEST(WhatKindOfChar, Nobasu)
{
	EXPECT_EQ(CK_ZEN_NOBASU, WhatKindOfChar(L'ー'));
}

TEST(WhatKindOfChar, Dakuten)
{
	EXPECT_EQ(CK_ZEN_DAKU, WhatKindOfChar(L'゛'));
	EXPECT_EQ(CK_ZEN_DAKU, WhatKindOfChar(L'゜'));
}

TEST(WhatKindOfChar, ZenkakuSymbols)
{
	ExpectEqualForEachChars(CK_ZEN_CSYM, L"＿０１２３４５６７８９ＡＢＣＤＥＦＧＨＩＪＫＬＭＮＯＰＱＲＳＴＵＶＷＸＹＺａｂｃｄｅｆｇｈｉｊｋｌｍｎｏｐｑｔｓｔｕｖｗｘｙｚ");
}

TEST(WhatKindOfChar, ZenkakuKigou)
{
	ExpectEqualForEachChars(CK_ZEN_KIGO, L"、。，．・：；？！´｀¨＾￣〃―‐／＼～∥｜…‥‘’“”（）〔〕［］｛｝〈〉《》「」『』【】＋－±×÷＝≠＜＞≦≧∞∴♂♀°′″℃￥＄￠￡％＃＆＊＠§☆★○●◎◇◆□■△▲▽▼※〒→←↑↓〓∈∋⊆⊇⊂⊃∪∩∧∨￢⇒⇔∀∃∠⊥⌒∂∇≡≒≪≫√∽∝∵∫∬Å‰♯♭♪†‡¶◯");
}

TEST(WhatKindOfChar, Hiragana)
{
	ExpectEqualForEachChars(CK_HIRA, L"ぁあぃいぅうぇえぉおかがきぎくぐけげこごさざしじすずせぜそぞただちぢっつづてでとどなにぬねのはばぱひびぴふぶぷへべぺほぼぽまみむめもゃやゅゆょよらりるれろゎわゐゑをんゔゕゖゝゞ");
}

TEST(WhatKindOfChar, Katakana)
{
	ExpectEqualForEachChars(CK_ZEN_KATA, L"ァアィイゥウェエォオカガキギクグケゲコゴサザシジスズセゼソゾタダチヂッツヅテデトドナニヌネノハバパヒビピフブプヘベペホボポマミムメモャヤュユョヨラリルレロヮワヰヱヲンヴヵヶヷヸヹヺヽヾ");
}

TEST(WhatKindOfChar, Greek)
{
	ExpectEqualForEachChars(CK_GREEK, L"ΑΒΓΔΕΖΗΘΙΚΛΜΝΞΟΠΡ΢ΣΤΥΦΧΨΩΪΫάέήίΰαβγδεζηθικλμνξοπρςστυφχψω");
}

TEST(WhatKindOfChar, Cyrillic)
{
	ExpectEqualForEachChars(CK_ZEN_ROS, L"ЀЁЂЃЄЅІЇЈЉЊЋЌЍЎЏАБВГДЕЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯабвгдежзийклмнопрстуфхцчшщъыьэюяѐёђѓєѕіїјљњћќѝўџѠѡѢѣѤѥѦѧѨѩѪѫѬѭѮѯѰѱѲѳѴѵѶѷѸѹѺѻѼѽѾѿҀҁ҂҃҄҅҆҇҈҉ҊҋҌҍҎҏҐґҒғҔҕҖҗҘҙҚқҜҝҞҟҠҡҢңҤҥҦҧҨҩҪҫҬҭҮүҰұҲҳҴҵҶҷҸҹҺһҼҽҾҿӀӁӂӃӄӅӆӇӈӉӊӋӌӍӎӏӐӑӒӓӔӕӖӗӘәӚӛӜӝӞӟӠӡӢӣӤӥӦӧӨөӪӫӬӭӮӯӰӱӲӳӴӵӶӷӸӹӺӻӼӽӾӿԀԁԂԃԄԅԆԇԈԉԊԋԌԍԎԏԐԑԒԓԔԕԖԗԘԙԚԛԜԝԞԟԠԡԢԣԤԥԦԧԨԩԪԫԬԭԮԯ");
	ExpectEqualForEachChars(CK_ZEN_ROS, L"\x2de0\x2de1\x2de2\x2de3\x2de4\x2de5\x2de6\x2de7\x2de8\x2de9\x2dea\x2deb\x2dec\x2ded\x2dee\x2def\x2df0\x2df1\x2df2\x2df3\x2df4\x2df5\x2df6\x2df7\x2df8\x2df9\x2dfa\x2dfb\x2dfc\x2dfd\x2dfe\x2dff");
	ExpectEqualForEachChars(CK_ZEN_ROS, L"ꙀꙁꙂꙃꙄꙅꙆꙇꙈꙉꙊꙋꙌꙍꙎꙏꙐꙑꙒꙓꙔꙕꙖꙗꙘꙙꙚꙛꙜꙝꙞꙟꙠꙡꙢꙣꙤꙥꙦꙧꙨꙩꙪꙫꙬꙭꙮ꙯꙰꙱꙲꙳ꙴꙵꙶꙷꙸꙹꙺꙻ꙼꙽꙾ꙿꚀꚁꚂꚃꚄꚅꚆꚇꚈꚉꚊꚋꚌꚍꚎꚏꚐꚑꚒꚓꚔꚕꚖꚗꚘꚙꚚꚛꚜꚝꚞꚟ");
}

TEST(WhatKindOfChar, BoxDrawing)
{
	ExpectEqualForEachChars(CK_ZEN_SKIGO, L"─━│┃┄┅┆┇┈┉┊┋┌┍┎┏┐┑┒┓└┕┖┗┘┙┚┛├┝┞┟┠┡┢┣┤┥┦┧┨┩┪┫┬┭┮┯┰┱┲┳┴┵┶┷┸┹┺┻┼┽┾┿╀╁╂╃╄╅╆╇╈╉╊╋╌╍╎╏═║╒╓╔╕╖╗╘╙╚╛╜╝╞╟╠╡╢╣╤╥╦╧╨╩╪╫╬╭╮╯╰╱╲╳╴╵╶╷╸╹╺╻╼╽╾╿");
}

TEST(WhatKindOfChar, SurrogatePairs)
{
//	EXPECT_EQ(CK_ETC, CWordParse::WhatKindOfChar(L"🌸", 2, 0));
//	EXPECT_EQ(CK_ZEN_ETC, CWordParse::WhatKindOfChar(L"𠮷", 2, 0));
	EXPECT_EQ(CK_ETC, CWordParse::WhatKindOfChar(L"\xd83c\xdf38", 2, 0));
	EXPECT_EQ(CK_ZEN_ETC, CWordParse::WhatKindOfChar(L"\xd842\xdfb7", 2, 0));
}

TEST(WhatKindOfChar, IVS)
{
//	EXPECT_EQ(CK_ETC, CWordParse::WhatKindOfChar(L"葛󠄀", 3, 0));
	EXPECT_EQ(CK_ZEN_ETC, CWordParse::WhatKindOfChar(L"\U0000845B\U000E0100"/*葛󠄀*/, 3, 0));
}

TEST(WhatKindOfTwoChars, ReturnsSameKindIfTwoKindsAreIdentical)
{
	EXPECT_EQ(CK_HIRA, CWordParse::WhatKindOfTwoChars(CK_HIRA, CK_HIRA));
	EXPECT_EQ(CK_LATIN, CWordParse::WhatKindOfTwoChars(CK_LATIN, CK_LATIN));
	EXPECT_EQ(CK_UDEF, CWordParse::WhatKindOfTwoChars(CK_UDEF, CK_UDEF));
	EXPECT_EQ(CK_CTRL, CWordParse::WhatKindOfTwoChars(CK_CTRL, CK_CTRL));
}

TEST(WhatKindOfTwoChars, MergesZenkakuNobasuIntoKanas)
{
	EXPECT_EQ(CK_HIRA, CWordParse::WhatKindOfTwoChars(CK_ZEN_NOBASU, CK_HIRA));
	EXPECT_EQ(CK_HIRA, CWordParse::WhatKindOfTwoChars(CK_HIRA, CK_ZEN_NOBASU));
	EXPECT_EQ(CK_ZEN_KATA, CWordParse::WhatKindOfTwoChars(CK_ZEN_NOBASU, CK_ZEN_KATA));
	EXPECT_EQ(CK_ZEN_KATA, CWordParse::WhatKindOfTwoChars(CK_ZEN_KATA, CK_ZEN_NOBASU));
}

TEST(WhatKindOfTwoChars, MergesZenkakuDakutenIntoKanas)
{
	EXPECT_EQ(CK_HIRA, CWordParse::WhatKindOfTwoChars(CK_ZEN_DAKU, CK_HIRA));
	EXPECT_EQ(CK_HIRA, CWordParse::WhatKindOfTwoChars(CK_HIRA, CK_ZEN_DAKU));
	EXPECT_EQ(CK_ZEN_KATA, CWordParse::WhatKindOfTwoChars(CK_ZEN_DAKU, CK_ZEN_KATA));
	EXPECT_EQ(CK_ZEN_KATA, CWordParse::WhatKindOfTwoChars(CK_ZEN_KATA, CK_ZEN_DAKU));
}

TEST(WhatKindOfTwoChars, MergesNobasuAndDakutenTogether)
{
	EXPECT_EQ(CK_ZEN_NOBASU, CWordParse::WhatKindOfTwoChars(CK_ZEN_DAKU, CK_ZEN_NOBASU));
	EXPECT_EQ(CK_ZEN_DAKU, CWordParse::WhatKindOfTwoChars(CK_ZEN_NOBASU, CK_ZEN_DAKU));
}

TEST(WhatKindOfTwoChars, TreatsLatinAsAlphanumeric)
{
	EXPECT_EQ(CK_CSYM, CWordParse::WhatKindOfTwoChars(CK_CSYM, CK_LATIN));
	EXPECT_EQ(CK_CSYM, CWordParse::WhatKindOfTwoChars(CK_LATIN, CK_CSYM));
}

TEST(WhatKindOfTwoChars, TreatsUserDefinedAsEtc)
{
	EXPECT_EQ(CK_ETC, CWordParse::WhatKindOfTwoChars(CK_ETC, CK_UDEF));
	EXPECT_EQ(CK_ETC, CWordParse::WhatKindOfTwoChars(CK_UDEF, CK_ETC));
}

TEST(WhatKindOfTwoChars, TreatsControlCharsAsEtc)
{
	EXPECT_EQ(CK_ETC, CWordParse::WhatKindOfTwoChars(CK_ETC, CK_CTRL));
	EXPECT_EQ(CK_ETC, CWordParse::WhatKindOfTwoChars(CK_CTRL, CK_ETC));
}

TEST(WhatKindOfTwoChars, ReturnsNullOnIncompatibleKinds)
{
	EXPECT_EQ(CK_NULL, CWordParse::WhatKindOfTwoChars(CK_HIRA, CK_LATIN));
}

TEST(WhatKindOfTwoChars4KW, ReturnsSameKindIfTwoKindsAreIdentical)
{
	EXPECT_EQ(CK_HIRA, CWordParse::WhatKindOfTwoChars4KW(CK_HIRA, CK_HIRA));
	EXPECT_EQ(CK_LATIN, CWordParse::WhatKindOfTwoChars4KW(CK_LATIN, CK_LATIN));
	EXPECT_EQ(CK_UDEF, CWordParse::WhatKindOfTwoChars4KW(CK_UDEF, CK_UDEF));
	EXPECT_EQ(CK_CTRL, CWordParse::WhatKindOfTwoChars4KW(CK_CTRL, CK_CTRL));
}

TEST(WhatKindOfTwoChars4KW, MergesZenkakuNobasuIntoKanas)
{
	EXPECT_EQ(CK_HIRA, CWordParse::WhatKindOfTwoChars4KW(CK_ZEN_NOBASU, CK_HIRA));
	EXPECT_EQ(CK_HIRA, CWordParse::WhatKindOfTwoChars4KW(CK_HIRA, CK_ZEN_NOBASU));
	EXPECT_EQ(CK_ZEN_KATA, CWordParse::WhatKindOfTwoChars4KW(CK_ZEN_NOBASU, CK_ZEN_KATA));
	EXPECT_EQ(CK_ZEN_KATA, CWordParse::WhatKindOfTwoChars4KW(CK_ZEN_KATA, CK_ZEN_NOBASU));
}

TEST(WhatKindOfTwoChars4KW, MergesZenkakuDakutenIntoKanas)
{
	EXPECT_EQ(CK_HIRA, CWordParse::WhatKindOfTwoChars4KW(CK_ZEN_DAKU, CK_HIRA));
	EXPECT_EQ(CK_HIRA, CWordParse::WhatKindOfTwoChars4KW(CK_HIRA, CK_ZEN_DAKU));
	EXPECT_EQ(CK_ZEN_KATA, CWordParse::WhatKindOfTwoChars4KW(CK_ZEN_DAKU, CK_ZEN_KATA));
	EXPECT_EQ(CK_ZEN_KATA, CWordParse::WhatKindOfTwoChars4KW(CK_ZEN_KATA, CK_ZEN_DAKU));
}

TEST(WhatKindOfTwoChars4KW, MergesNobasuAndDakutenTogether)
{
	EXPECT_EQ(CK_ZEN_NOBASU, CWordParse::WhatKindOfTwoChars4KW(CK_ZEN_DAKU, CK_ZEN_NOBASU));
	EXPECT_EQ(CK_ZEN_DAKU, CWordParse::WhatKindOfTwoChars4KW(CK_ZEN_NOBASU, CK_ZEN_DAKU));
}

TEST(WhatKindOfTwoChars4KW, TreatsLatinAsAlphanumeric)
{
	EXPECT_EQ(CK_CSYM, CWordParse::WhatKindOfTwoChars4KW(CK_CSYM, CK_LATIN));
	EXPECT_EQ(CK_CSYM, CWordParse::WhatKindOfTwoChars4KW(CK_LATIN, CK_CSYM));
}

TEST(WhatKindOfTwoChars4KW, TreatsUserDefinedAsAlphanumeric)
{
	EXPECT_EQ(CK_CSYM, CWordParse::WhatKindOfTwoChars4KW(CK_CSYM, CK_UDEF));
	EXPECT_EQ(CK_CSYM, CWordParse::WhatKindOfTwoChars4KW(CK_UDEF, CK_CSYM));
}

TEST(WhatKindOfTwoChars4KW, LeavesControlCharsAsIs)
{
	EXPECT_EQ(CK_NULL, CWordParse::WhatKindOfTwoChars4KW(CK_ETC, CK_CTRL));
	EXPECT_EQ(CK_NULL, CWordParse::WhatKindOfTwoChars4KW(CK_CTRL, CK_ETC));
}

TEST(WhatKindOfTwoChars4KW, ReturnsNullOnIncompatibleKinds)
{
	EXPECT_EQ(CK_NULL, CWordParse::WhatKindOfTwoChars4KW(CK_HIRA, CK_LATIN));
}

TEST(SearchPrevWordPosition, ReturnsFalseWhenIndexIsZero)
{
	EXPECT_FALSE(CWordParse::SearchPrevWordPosition(L"",
				CLogicInt(0), CLogicInt(0), nullptr, FALSE));
}

TEST(SearchPrevWordPosition, RespectsBooleanArgument)
{
	CLogicInt columnNew;
	bool result;
	result = CWordParse::SearchPrevWordPosition(L" sakura !",
			CLogicInt(9), CLogicInt(8), &columnNew, FALSE);
	EXPECT_TRUE(result);
	EXPECT_EQ(1, columnNew);

	result = CWordParse::SearchPrevWordPosition(L" sakura !",
			CLogicInt(9), CLogicInt(8), &columnNew, TRUE);
	EXPECT_TRUE(result);
	EXPECT_EQ(7, columnNew);
}

TEST(WordPosition, RejectsLengthsAndIndicesOutsideLogicalCoordinates)
{
	constexpr size_t tooLarge = static_cast<size_t>(INT_MAX) + 1;
	CLogicInt result(7);
	for( const auto search : { CWordParse::SearchNextWordPosition,
			CWordParse::SearchNextWordPosition4KW, CWordParse::SearchPrevWordPosition } ){
		EXPECT_FALSE(search(L"x", tooLarge, 0, &result, FALSE));
		EXPECT_FALSE(search(L"x", 1, tooLarge, &result, FALSE));
		EXPECT_EQ(7, result);
	}
}

TEST(SearchNextWordPosition, ReturnsFalseWhenIndexIsAtEndOfString)
{
	EXPECT_FALSE(CWordParse::SearchNextWordPosition(L"",
				CLogicInt(0), CLogicInt(0), nullptr, FALSE));
}

TEST(SearchNextWordPosition, StopsAtIncompatibleKinds)
{
	CLogicInt columnNew;
	EXPECT_TRUE(CWordParse::SearchNextWordPosition(L"sakura!",
				CLogicInt(7), CLogicInt(0), &columnNew, FALSE));
	EXPECT_EQ(6, columnNew);
}

TEST(SearchNextWordPosition, RespectsBooleanArgument)
{
	CLogicInt columnNew;
	bool result;
	result = CWordParse::SearchNextWordPosition(L"sakura editor",
			CLogicInt(13), CLogicInt(0), &columnNew, FALSE);
	EXPECT_TRUE(result);
	EXPECT_EQ(7, columnNew);

	result = CWordParse::SearchNextWordPosition(L"sakura editor",
			CLogicInt(13), CLogicInt(0), &columnNew, TRUE);
	EXPECT_TRUE(result);
	EXPECT_EQ(6, columnNew);
}

TEST(SearchNextWordPosition4KW, ReturnsFalseWhenIndexIsAtEndOfString)
{
	EXPECT_FALSE(CWordParse::SearchNextWordPosition4KW(L"",
				CLogicInt(0), CLogicInt(0), nullptr, FALSE));
}

TEST(SearchNextWordPosition4KW, StopsAtIncompatibleKinds)
{
	CLogicInt columnNew;
	EXPECT_TRUE(CWordParse::SearchNextWordPosition4KW(L"@sakura!",
				CLogicInt(8), CLogicInt(0), &columnNew, FALSE));
	EXPECT_EQ(7, columnNew);
}

TEST(WhereCurrentWord_2, ReturnsFalseIfIndexIsAtNewLineOrEOS)
{
	CLogicInt from, to;
	EXPECT_FALSE(CWordParse::WhereCurrentWord_2(L"sakura", CLogicInt(6),
			CLogicInt(6), false, &from, &to, nullptr, nullptr));
	EXPECT_EQ(6, from);
	EXPECT_EQ(6, to);
	EXPECT_FALSE(CWordParse::WhereCurrentWord_2(L"sakura\n", CLogicInt(7),
			CLogicInt(6), false, &from, &to, nullptr, nullptr));
	EXPECT_EQ(6, from);
	EXPECT_EQ(6, to);
}

TEST(WhereCurrentWord_2, RespectsExtEolFlag)
{
	CLogicInt from, to;
	EXPECT_FALSE(CWordParse::WhereCurrentWord_2(L"sakura\x85", CLogicInt(7),
			CLogicInt(6), true, &from, &to, nullptr, nullptr));
	EXPECT_EQ(6, from);
	EXPECT_EQ(6, to);
	EXPECT_TRUE(CWordParse::WhereCurrentWord_2(L"sakura\x85", CLogicInt(7),
			CLogicInt(6), false, &from, &to, nullptr, nullptr));
	EXPECT_EQ(6, from);
	EXPECT_EQ(7, to);
}

TEST(WhereCurrentWord_2, ReturnsCMemoryIfSpecified)
{
	CLogicInt from, to;
	CNativeW word, wordLeft;
	bool result = CWordParse::WhereCurrentWord_2(L"sakura editor",
		   CLogicInt(13), CLogicInt(10), false, &from, &to, &word, &wordLeft);
	EXPECT_TRUE(result);
	EXPECT_EQ(7, from);
	EXPECT_EQ(13, to);
	EXPECT_EQ(word, L"editor");
	EXPECT_EQ(wordLeft, L"edi");
}

} // namespace parse

TEST(EditorConfigIndentation, AppliesFirstMatchingSectionAndKeepsTheTabSentinel)
{
	std::istringstream input(
		"\xef\xbb\xbf# UTF-8\nroot = true\n[*.txt]\nindent_style = space\nindent_size = 4\n"
		"[*.{h,CPP}]\nIndent_Style = TAB\nindent_size = tab\n[*.cpp]\nindent_style = space\nindent_size = 2\n");
	const auto first = ParseEditorConfigIndentation(input, ".cpp");
	ASSERT_TRUE(first);
	EXPECT_EQ(IndentationStyle::Character::Tabs, first->character);
	EXPECT_EQ(-1, first->tabSpace);

	std::istringstream spaces("[*.cpp]\nindent_style = space\nindent_size = 2\n");
	const auto second = ParseEditorConfigIndentation(spaces, ".cpp");
	ASSERT_TRUE(second);
	EXPECT_EQ(IndentationStyle::Character::Spaces, second->character);
	EXPECT_EQ(2, second->tabSpace);
}

TEST(EditorConfigIndentation, StopsOnRootOrIncompleteMatchAndRejectsPartialConfiguration)
{
	std::istringstream unmatched("[*.h]\nindent_style = tab\nindent_size = 4\n");
	EXPECT_FALSE(ParseEditorConfigIndentation(unmatched, ".cpp"));

	std::istringstream root("\xef\xbb\xbfroot = true\n[*.h]\nindent_style = tab\nindent_size = 4\n");
	const auto stopped = ParseEditorConfigIndentation(root, ".cpp");
	ASSERT_TRUE(stopped);
	EXPECT_EQ(IndentationStyle::Character::Unknown, stopped->character);

	std::istringstream incomplete("[*.cpp]\nindent_style = space\n[*.cpp]\nindent_style = tab\nindent_size = 4\n");
	const auto fallback = ParseEditorConfigIndentation(incomplete, ".cpp");
	ASSERT_TRUE(fallback);
	EXPECT_EQ(IndentationStyle::Character::Unknown, fallback->character);

	std::istringstream invalid("[*.cpp]\nindent_style = space\nindent_size = 4\n[*.h]\nindent_size = invalid\n");
	EXPECT_FALSE(ParseEditorConfigIndentation(invalid, ".cpp"));
}
