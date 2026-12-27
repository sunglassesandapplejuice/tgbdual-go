#include "gb.h"
#include <algorithm>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

struct json_value {
	using array_type=std::vector<json_value>;
	using object_type=std::map<std::string,json_value>;
	std::variant<unsigned int,std::string,array_type,object_type> data;

	unsigned int number() const { return std::get<unsigned int>(data); }
	const std::string &string() const { return std::get<std::string>(data); }
	const array_type &array() const { return std::get<array_type>(data); }
	const json_value &at(const std::string &key) const { return std::get<object_type>(data).at(key); }
};

// Supports only the JSON used by the SM83 suite: compact objects, arrays,
// unescaped strings and unsigned integers.
class json_parser {
public:
	explicit json_parser(const std::string &input):input(input) {}

	json_value parse()
	{
		json_value result=parse_value();
		if (position!=input.size())
			fail("trailing data");
		return result;
	}

private:
	const std::string &input;
	size_t position=0;

	[[noreturn]] void fail(const std::string &message) const
	{
		throw std::runtime_error(message+" at byte "+std::to_string(position));
	}

	bool consume(char value)
	{
		if (position>=input.size()||input[position]!=value)
			return false;
		position++;
		return true;
	}

	void expect(char value)
	{
		if (!consume(value))
			fail(std::string("expected '")+value+"'");
	}

	std::string parse_string()
	{
		expect('"');
		size_t start=position;
		position=std::min(input.find('"',start),input.size());
		expect('"');
		return input.substr(start,position-start-1);
	}

	json_value parse_value()
	{
		if (consume('{')){
			json_value::object_type object;
			do {
				std::string key=parse_string();
				expect(':');
				object.emplace(std::move(key),parse_value());
			} while (consume(','));
			expect('}');
			return {std::move(object)};
		}
		if (consume('[')){
			json_value::array_type array;
			do {
				array.push_back(parse_value());
			} while (consume(','));
			expect(']');
			return {std::move(array)};
		}
		if (position<input.size()&&input[position]=='"')
			return {parse_string()};

		unsigned int number=0;
		const char *start=input.data()+position;
		auto [end,error]=std::from_chars(start,input.data()+input.size(),number);
		if (error!=std::errc())
			fail("expected JSON value");
		position+=end-start;
		return {number};
	}
};

std::string hex_value(unsigned int value,int width=2)
{
	std::ostringstream output;
	output<<"0x"<<std::uppercase<<std::hex<<std::setw(width)<<std::setfill('0')<<value;
	return output.str();
}

byte gb_flags_to_cpu(byte flags)
{
	return ((flags&0x80)?0x40:0)|((flags&0x40)?0x02:0)|
	       ((flags&0x20)?0x10:0)|((flags&0x10)?0x01:0);
}

byte cpu_flags_to_gb(byte flags)
{
	return ((flags&0x40)?0x80:0)|((flags&0x02)?0x40:0)|
	       ((flags&0x10)?0x20:0)|((flags&0x01)?0x10:0);
}

void reset_machine(gb &machine)
{
	cpu *processor=machine.get_cpu();
	std::memset(machine.get_regs(),0,sizeof(gb_regs));
	processor->reset();
	std::fill_n(processor->get_sm83_memory(),0x10000,0);
}

bool is_suite_file(const std::filesystem::path &path)
{
	static const std::regex opcode_name("^(?:[0-9a-fA-F]{2}|cb [0-9a-fA-F]{2})\\.json$");
	return std::regex_match(path.filename().string(),opcode_name);
}

void run_case(gb &machine,const json_value &test,const std::string &file_name,
              size_t &failed_tests)
{
	const json_value &initial=test.at("initial");
	const json_value &expected=test.at("final");
	cpu *processor=machine.get_cpu();
	byte *memory=processor->get_sm83_memory();
	cpu_regs *registers=processor->get_regs();
	const std::pair<std::string,byte &> byte_registers[]={
		{"a",registers->AF.b.h},
		{"b",registers->BC.b.h},{"c",registers->BC.b.l},
		{"d",registers->DE.b.h},{"e",registers->DE.b.l},
		{"h",registers->HL.b.h},{"l",registers->HL.b.l},
	};

	reset_machine(machine);
	for (const auto &[name,value]:byte_registers)
		value=(byte)initial.at(name).number();
	registers->AF.b.l=gb_flags_to_cpu((byte)initial.at("f").number());
	registers->PC=(word)initial.at("pc").number();
	registers->SP=(word)initial.at("sp").number();
	for (const json_value &entry:initial.at("ram").array())
		memory[(word)entry.array().at(0).number()]=(byte)entry.array().at(1).number();

	int expected_clocks=(int)test.at("cycles").array().size()*4;
	int starting_clock=processor->get_clock();
	processor->exec(expected_clocks);
	int clock_delta=processor->get_clock()-starting_clock;

	std::vector<std::string> mismatches;
	auto check=[&](const std::string &what,unsigned int wanted,unsigned int actual,int width=2) {
		if (actual!=wanted)
			mismatches.push_back(what+": expected "+hex_value(wanted,width)+", got "+hex_value(actual,width));
	};
	for (const auto &[name,value]:byte_registers)
		check("register "+name,expected.at(name).number(),value);
	check("register f",expected.at("f").number(),cpu_flags_to_gb(registers->AF.b.l));
	check("register pc",expected.at("pc").number(),registers->PC,4);
	check("register sp",expected.at("sp").number(),registers->SP,4);
	for (const json_value &entry:expected.at("ram").array()){
		word address=(word)entry.array().at(0).number();
		check("memory "+hex_value(address,4),entry.array().at(1).number(),memory[address]);
	}
	if (clock_delta!=expected_clocks)
		mismatches.push_back("clock count: expected "+std::to_string(expected_clocks)+", got "+std::to_string(clock_delta));

	if (!mismatches.empty()){
		failed_tests++;
		std::cerr<<"FAIL "<<file_name<<" / "<<test.at("name").string()<<'\n';
		for (const std::string &mismatch:mismatches)
			std::cerr<<"  "<<mismatch<<'\n';
	}
}

void run_halt_regressions(gb &machine,size_t &total_tests,size_t &failed_tests)
{
	cpu *processor=machine.get_cpu();
	auto initialize=[&]() {
		reset_machine(machine);
		cpu_regs *registers=processor->get_regs();
		registers->AF.w=0;
		registers->PC=0xC000;
		registers->SP=0xD000;
		processor->get_sm83_memory()[0xC000]=0x76;
		processor->get_sm83_memory()[0xC001]=0x3C;
	};
	auto check=[&](const std::string &name,bool passed) {
		total_tests++;
		if (!passed){
			failed_tests++;
			std::cerr<<"FAIL HALT / "<<name<<'\n';
		}
	};

	initialize();
	processor->exec(12);
	check("PC advances past opcode",processor->get_regs()->PC==0xC001&&*processor->get_halt());
	processor->exec(4);
	check("next instruction waits while halted",processor->get_regs()->PC==0xC001&&
	      processor->get_regs()->AF.b.h==0&&*processor->get_halt());

	initialize();
	processor->exec(12);
	machine.get_regs()->IE=1;
	machine.get_regs()->IF=1;
	processor->get_sm83_memory()[0x0040]=0x00;
	processor->exec(4);
	check("interrupt saves next instruction address",processor->get_regs()->SP==0xCFFE&&
	      processor->get_sm83_memory()[0xCFFE]==0x01&&
	      processor->get_sm83_memory()[0xCFFF]==0xC0&&
	      processor->get_regs()->PC==0x0041&&!*processor->get_halt());
}

}

int main(int argc,char **argv)
{
	if (argc!=2){
		std::cerr<<"Usage: "<<argv[0]<<" <sm83-suite-directory>\n";
		return 2;
	}
	std::filesystem::path suite_root(argv[1]);
	if (std::filesystem::is_directory(suite_root/"v1"))
		suite_root/="v1";
	if (!std::filesystem::is_directory(suite_root)){
		std::cerr<<"SM83 suite directory not found: "<<suite_root<<'\n';
		return 2;
	}
	std::vector<std::filesystem::path> files;
	for (const auto &entry:std::filesystem::directory_iterator(suite_root))
		if (entry.is_regular_file()&&is_suite_file(entry.path()))
			files.push_back(entry.path());
	std::sort(files.begin(),files.end());
	if (files.empty()){
		std::cerr<<"No SM83 opcode JSON files found in "<<suite_root<<'\n';
		return 2;
	}

	gb machine(NULL,false,false);
	size_t total_tests=0;
	size_t failed_tests=0;
	try {
		for (const auto &path:files){
			std::ifstream input(path);
			if (!input)
				throw std::runtime_error("cannot open "+path.string());
			std::string contents((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
			const json_value tests=json_parser(contents).parse();
			for (const json_value &test:tests.array()){
				total_tests++;
				run_case(machine,test,path.filename().string(),failed_tests);
			}
		}
		run_halt_regressions(machine,total_tests,failed_tests);
	} catch (const std::exception &error){
		std::cerr<<"SM83 runner error: "<<error.what()<<'\n';
		return 2;
	}
	std::cout<<"SM83: "<<files.size()<<" files, "<<total_tests<<" tests, "
	         <<(total_tests-failed_tests)<<" passed, "<<failed_tests<<" failed\n";
	return failed_tests?1:0;
}