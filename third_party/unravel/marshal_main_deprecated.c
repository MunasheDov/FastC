#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#define MARSHAL_INTERNAL
#include "marshal.h"

#ifdef DEPRICATED

size_t marshal_member_size_lookup_table[256] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 18, 20, 22, 24, 26, 28, 30, 32, 34, 36, 38, 40, 42, 44, 46, 48, 52, 56, 60, 64, 68, 72, 76, 80, 84, 88, 92, 96, 100, 104, 108, 112, 120, 128, 136, 144, 152, 160, 168, 176, 184, 192, 200, 208, 216, 224, 232, 240, 256, 272, 288, 304, 320, 336, 352, 368, 384, 400, 416, 432, 448, 464, 480, 496, 528, 560, 592, 624, 656, 688, 720, 752, 784, 816, 848, 880, 912, 944, 976, 1008, 1072, 1136, 1200, 1264, 1328, 1392, 1456, 1520, 1584, 1648, 1712, 1776, 1840, 1904, 1968, 2032, 2160, 2288, 2416, 2544, 2672, 2800, 2928, 3056, 3184, 3312, 3440, 3568, 3696, 3824, 3952, 4080, 4336, 4592, 4848, 5104, 5360, 5616, 5872, 6128, 6384, 6640, 6896, 7152, 7408, 7664, 7920, 8176, 8688, 9200, 9712, 10224, 10736, 11248, 11760, 12272, 12784, 13296, 13808, 14320, 14832, 15344, 15856, 16368, 17392, 18416, 19440, 20464, 21488, 22512, 23536, 24560, 25584, 26608, 27632, 28656, 29680, 30704, 31728, 32752, 34800, 36848, 38896, 40944, 42992, 45040, 47088, 49136, 51184, 53232, 55280, 57328, 59376, 61424, 63472, 65520, 69616, 73712, 77808, 81904, 86000, 90096, 94192, 98288, 102384, 106480, 110576, 114672, 118768, 122864, 126960, 131056, 139248, 147440, 155632, 163824, 172016, 180208, 188400, 196592, 204784, 212976, 221168, 229360, 237552, 245744, 253936, 262128, 278512, 294896, 311280, 327664, 344048, 360432, 376816, 393200, 409584, 425968, 442352, 458736, 475120, 491504, 507888, 524272, 557040, 589808, 622576, 655344, 688112, 720880, 753648, 786416, 819184, 851952, 884720, 917488, 950256, 983024, 1015792, 1048560};



size_t marshal_verify_division_only(uint8 *data, size_t size)
{

	uint64 value64;
	uint32 value32;
	uint16 enum_size, value16;
	uint8 controll, byte, *start, *end;
	end = data + size;
	start = data;
	while(end != data)
	{
		controll = *data & MARSHAL_CONTROL_MASK;
		switch(controll)
		{
			case MARSHAL_BTO_STRUCT_HEADER :
				printf("MARSHAL_BTO_STRUCT_HEADER %u\n", (data[0] >> 3) + 2);
				data += (size_t)(data[0] >> 3) + 2;
			break;
			case MARSHAL_BTO_STRUCT_MEMBER :
				printf("MARSHAL_BTO_STRUCT_MEMBER %u\n", data[MARSHAL_MLO_HEADER_SIZE] + MARSHAL_MEMBER_MIN_HEADER_SIZE);
				data += data[MARSHAL_MLO_HEADER_SIZE] + MARSHAL_MEMBER_MIN_HEADER_SIZE;
			break;
			case MARSHAL_BTO_ENUM_ORDERD :
			case MARSHAL_BTO_ENUM_UNORDERD :
				printf("MARSHAL_BTO_ENUM_UNORDERD %u\n", ((size_t)data[MARSHAL_EML_SIZE_HIGH] << 8) | (size_t)data[MARSHAL_EML_SIZE_LOW]);
				data += ((size_t)data[MARSHAL_EML_SIZE_HIGH] << 8) | (size_t)data[MARSHAL_EML_SIZE_LOW]; 
			break;
			case MARSHAL_BTO_ALLOCATION :
			return data - start;
			default :
			return 0;
		}
	}
}

/*
int marshal_verify(uint8 *data, size_t size, size_t *division_point)
{
	boolean allocation;
	uint8 type;
	size_t s, i, tail_size, name_offset;
	uint32 value32;
	uint struct_count = 0, member_count = 1, enum_count = 0, type_count = 64, enums_used = 0, types_used = 0;
	while(size != 0)
	{
		switch(*data & MARSHAL_CONTROL_MASK)
		{
			case MARSHAL_BTO_STRUCT_HEADER :

				s = (*data >> MARSHAL_STRUCT_CONTROL_SIZE_SHIFT);
				data++;
				if(s + 1 >= size)
				{
					printf("Marshal Error: Verification: Not enough space for struct\n");
					return FALSE;
				}
				if(data[s] != 0)
				{
					printf("Marshal Error: Verification: Struct not properly terminated\n");
					return FALSE;
				}
				data += s + 0;
				size -= s + 1;
				struct_count++;
				if((*data & MARSHAL_CONTROL_MASK) != MARSHAL_BTO_STRUCT_MEMBER)
				{
					printf("Marshal Error: Verification: Struct without members!\n");
					return FALSE;
				}
			break;
			case MARSHAL_BTO_STRUCT_MEMBER :
				s = data[MARSHAL_MLO_HEADER_SIZE] + MARSHAL_MEMBER_MIN_HEADER_SIZE;
				if(s > size)
				{
					printf("Marshal Error: Verification: Not enough space for member\n");
					return FALSE;
				}
				type = data[MARSHAL_MLO_HEADER_SIZE] >> MARSHAL_MEMBER_CONTROL_TYPE_SHIFT;

				if(data[MARSHAL_MLO_UNIT_SIZE] & MARSHAL_MEMBER_UNIT_MASK)
					name_offset = MARSHAL_MLO_NAME_START + sizeof(uint32) - 1;
				else				
					name_offset = MARSHAL_MLO_NAME_START;
				for(i = name_offset; data[i] != '\0';)
				{
					if(++i == s)
					{
						printf("Marshal Error: Verification: Missing Null termination in member\n");
						return FALSE;
					}
				}
				tail_size = 0;
				if(i + tail_size < name_offset &&
					   data[s - 1] != 0) // comment
				{
					printf("Marshal Error: Verification: Missing Null termination in member comment\n");
					return FALSE;
				}
				size -= s;
				data += s;
			break;
			case MARSHAL_BTO_ENUM_ORDERD :
			case MARSHAL_BTO_ENUM_UNORDERD :
				return TRUE;
			break;
			case MARSHAL_BTO_ALLOCATION :
				s = marshal_allocation_type(data);
				if(s < MARSHAL_TYPE_CUSTOM_ID_START && s >= MARSHAL_TYPE_END_OF_KNOWN)
				{
					printf("Marshal Error: Verification: Allocation has unknown type\n");
					return FALSE;
				}
				if(s >= MARSHAL_TYPE_ROOT_STRUCT + struct_count)
				{
					printf("Marshal Error: Verification: Allocation has unknown type\n");
					return FALSE;
				}
				s = (((size_t)data[2]) | 
					(((size_t)data[3]) << 8) |
					(((size_t)data[4]) << 16) |
					(((size_t)data[5]) << 24) |
					(((size_t)data[6]) << 32)) + 7;
				if(s > size)
				{
					printf("Marshal Error: Verification: Allocation out of bound size\n");
					return FALSE;
				}
				s += 11;
				size -= s;
				data += s;
			case MARSHAL_BTO_RESERVED_1 :
			case MARSHAL_BTO_RESERVED_2 :
				return TRUE;
			break;
			case MARSHAL_BTO_RESERVED_3 :
				return TRUE;
			break;
		}
	}
	if(enum_count < enums_used)
	{
		printf("Marshal Error: Verification: Enum using non existing Enum\n");
		return FALSE;
	}
	if(type_count < types_used)
	{
		printf("Marshal Error: Verification: Pointer pointing to non existing type\n");
		return FALSE;
	}
	return TRUE;
}*/

uint8 marshal_control_type(uint8 *data)
{
	return *data & MARSHAL_CONTROL_MASK;
}

size_t marshal_member_data_size(uint8 *data)
{
	return marshal_member_size_lookup_table[data[MARSHAL_MLO_DATA_SIZE]];
}


char *marshal_struct_name(uint8 *data)
{
	return (char *)&data[1];
}


size_t marshal_block_size(uint8 *data)
{
	uint64 value64;
	uint32 value32;
	uint16 enum_size, value16;
	uint8 controll, byte;
	controll = *data & MARSHAL_CONTROL_MASK;
	switch(controll)
	{
		case MARSHAL_BTO_STRUCT_HEADER :
			return (data[0] >> 3) + 2;
		case MARSHAL_BTO_STRUCT_MEMBER :
			return data[MARSHAL_MLO_HEADER_SIZE] + MARSHAL_MEMBER_MIN_HEADER_SIZE;
		case MARSHAL_BTO_ENUM_ORDERD :
		case MARSHAL_BTO_ENUM_UNORDERD :
			return (((size_t)data[MARSHAL_EML_SIZE_HIGH]) << 8) | (size_t)data[MARSHAL_EML_SIZE_LOW]; 
		case MARSHAL_BTO_ALLOCATION :
			return (((size_t)data[2]) | 
				(((size_t)data[3]) << 8) |
				(((size_t)data[4]) << 16) |
				(((size_t)data[5]) << 24) |
				(((size_t)data[6]) << 32)) + MARSHAL_PACK_ALLOCATION_HEADER_SIZE;
	}
}



uint32 marshal_member_storage_type(uint8 *data)
{
	return (uint32)((data[MARSHAL_MLO_TYPE_LOW] >> 5) & 0xFF) | ((uint32)data[MARSHAL_MLO_TYPE_HIGH] << 3);
}

uint32 marshal_member_unit_type(uint8 *data)
{
	uint32 unit;
	if(data[MARSHAL_MLO_UNIT_SIZE] & MARSHAL_MEMBER_UNIT_MASK)
	{
		memcpy(&unit, &data[MARSHAL_MLO_UNIT_START], sizeof(uint32));
		return unit;
	}
	return (uint32)data[MARSHAL_MLO_UNIT_START];
}

char *marshal_member_name_old(uint8 *data)
{
	if(data[MARSHAL_MLO_UNIT_SIZE] & MARSHAL_MEMBER_UNIT_MASK)
		return (char *)&data[MARSHAL_MLO_UNIT_START + sizeof(uint32)];
	return (char *)&data[MARSHAL_MLO_UNIT_START + sizeof(uint8)];
}

size_t marshal_member_vector(uint8 *data)
{
	return marshal_member_size_lookup_table[data[MARSHAL_MLO_DATA_SIZE]] << marshal_type_shift[data[MARSHAL_MLO_DATA_SIZE]];
}

size_t marshal_member_sizeof(uint8 *data)
{
	if(data[MARSHAL_MLO_INDIRECTION] & MARSHAL_MEMBER_INDIRECTION_MASK)
		return sizeof(uint32);
	return marshal_member_size_lookup_table[data[MARSHAL_MLO_DATA_SIZE]]; 
}

boolean marshal_member_indirection(uint8 *data)
{
	return !!(data[MARSHAL_MLO_INDIRECTION] & MARSHAL_MEMBER_INDIRECTION_MASK);
}


char *marshal_member_comment(uint8 *data)
{
	uint8 *d, type, *tmp;
	if(data[MARSHAL_MLO_UNIT_SIZE] & MARSHAL_MEMBER_UNIT_MASK)
		d = &data[MARSHAL_MLO_UNIT_START + sizeof(uint32)];
	else
		d = &data[MARSHAL_MLO_UNIT_START + sizeof(uint8)];
	while(*d++ != '\0');
	tmp = data + data[MARSHAL_MLO_HEADER_SIZE] + MARSHAL_MEMBER_MIN_HEADER_SIZE;
	if(d == data + data[MARSHAL_MLO_HEADER_SIZE] + MARSHAL_MEMBER_MIN_HEADER_SIZE)
		return NULL;
	return (char *)d;
}

#define MARSHAL_TYPE_SELECT_LARGE 18

size_t marshal_struct_pack_old(uint8 *data, char *name)
{
	uint i;
	char *n;
	data[MARSHAL_MLO_CONTROL] = MARSHAL_BTO_STRUCT_HEADER;
	n = &data[1];
	for(i = 0; i < 63 && name[i] != 0; i++)
		n[i] = name[i];
	n[i] = 0;
	data[MARSHAL_MLO_CONTROL] |= (i << 3);
	return 2 + i;
}


size_t marshal_member_pack_old(uint8 *data, uint32 type, boolean indirection, uint32 vector, char *name, uint32 unit, char *comment)
{
	size_t size;
	uint i;
	char *n, *end;
	data[MARSHAL_MLO_CONTROL] = MARSHAL_BTO_STRUCT_MEMBER;
	if(indirection)
		data[MARSHAL_MLO_INDIRECTION] |= MARSHAL_MEMBER_INDIRECTION_MASK;
	
	data[MARSHAL_MLO_TYPE_LOW] |= (type << 5) & 0xFF;
	data[MARSHAL_MLO_TYPE_HIGH] = (type >> 3) & 0xFF;
	if(type != MARSHAL_TYPE_TEXT && vector > 4)
		vector = 4;
	if(type < MARSHAL_TYPE_END_OF_KNOWN)
		vector *= marshal_type_size[type];
	for(i = 0; i < 255 && vector > marshal_member_size_lookup_table[i]; i++);
	data[MARSHAL_MLO_DATA_SIZE] = i;
	
	if(unit > 255)
	{
		data[MARSHAL_MLO_UNIT_SIZE] |= MARSHAL_MEMBER_UNIT_MASK;
		memcpy(&data[MARSHAL_MLO_UNIT_START], &unit, sizeof(uint32));
		n = (char *)&data[MARSHAL_MLO_UNIT_START + sizeof(uint32)];
	}else
	{
		data[MARSHAL_MLO_UNIT_START] = (uint8)unit;
		n = (char *)&data[MARSHAL_MLO_UNIT_START + 1];
	}

	for(i = 0; i < 64 && name[i] != 0; i++)
		n[i] = name[i];
	n[i] = 0;
	n += i + 1;
	if(comment != NULL)
	{
		end = (char *)data + 256 + 3;
		for(i = 0; n != end && comment[i] != 0; i++)
			*n++ = comment[i];
		*n++ = '\0';
	}
	i = ((uint8 *)n - data);
	data[MARSHAL_MLO_HEADER_SIZE] = ((uint8 *)n - data) - MARSHAL_MEMBER_MIN_HEADER_SIZE;
	return ((uint8 *)n - data);
}

void marshal_print_struct(uint8 *buffer, size_t size)
{
	size_t type_size, vector;
	uint i;
	char *comment, *struct_name = NULL;
	for(i = 0; i < size; i += marshal_block_size(&buffer[i]))
	{
		if(struct_name != NULL && (buffer[i] & MARSHAL_CONTROL_MASK) != MARSHAL_BTO_STRUCT_MEMBER)
		{
			printf("}%s;", struct_name);
			struct_name = NULL;
		}
		switch(buffer[i] & MARSHAL_CONTROL_MASK)
		{
			case MARSHAL_BTO_STRUCT_HEADER :
				struct_name = marshal_struct_name(&buffer[i]);
				printf("typedef struct{\n");
			break;
			case MARSHAL_BTO_STRUCT_MEMBER :
				printf("\t%s %s", marshal_type_c_names[marshal_member_storage_type(&buffer[i])],
									marshal_member_name_old(&buffer[i]));
				type_size = marshal_type_size[marshal_member_storage_type(&buffer[i])];
				vector = marshal_member_data_size(&buffer[i]);
				if(vector >= type_size << 1)
					printf("[%u]", vector / type_size);

				comment = marshal_member_comment(&buffer[i]);
				if(comment != NULL)
					printf(";/* %s */\n", comment);
				else
					printf(";\n");
				//   marshal_member_unit_type(&buffer[i]),
			break;
			case MARSHAL_BTO_ENUM_ORDERD :
			case MARSHAL_BTO_ENUM_UNORDERD :
			break;
			case MARSHAL_BTO_ALLOCATION :
			break;
			case MARSHAL_BTO_RESERVED_1 :
			break;
			case MARSHAL_BTO_RESERVED_2 :
			break;
			case MARSHAL_BTO_RESERVED_3 :
			break;
		}
	}
}

size_t MARSHAL_PACK_STRUCT_SIZE_GETof(uint8 *buffer, size_t size)
{
	size_t member_size, output = 0;
	uint i;
	if((*buffer & MARSHAL_CONTROL_MASK) == MARSHAL_BTO_STRUCT_HEADER)
	{
		member_size = (buffer[MARSHAL_MLO_HEADER_SIZE] >> 3) + 2;;
		size -= member_size;
		buffer += member_size;
	}
	for(i = 0; i < size; i += member_size)
	{
		if((*buffer & MARSHAL_CONTROL_MASK) != MARSHAL_BTO_STRUCT_MEMBER)
			return output;
		output += marshal_member_size_lookup_table[buffer[MARSHAL_MLO_DATA_SIZE]];
		member_size = buffer[MARSHAL_MLO_HEADER_SIZE] + MARSHAL_MEMBER_MIN_HEADER_SIZE;
		buffer += member_size;
	}
	return output;
}



MarshalTypeID marshal_allocation_type(uint8 *buffer)
{
	return (((uint)buffer[1]) << 5) + (uint)(buffer[0] >> 3);
}

size_t marshal_allocation_content_sizeof(uint8 *buffer)
{
	return ((size_t)buffer[2]) | 
		(((size_t)buffer[3]) << 8) |
		(((size_t)buffer[4]) << 16) |
		(((size_t)buffer[5]) << 24) |
		(((size_t)buffer[6]) << 32);
}

uint32 marshal_allocation_allocation_id(uint8 *buffer)
{
	return ((size_t)buffer[7]) | 
		(((size_t)buffer[8]) << 8) |
		(((size_t)buffer[9]) << 16) |
		(((size_t)buffer[10]) << 24);
}


uint8 *marshal_allocation_content(uint8 *buffer)
{
	return &buffer[11];
}

size_t marshal_allocation_size(uint8 *buffer, size_t content_size)
{
	return MARSHAL_PACK_ALLOCATION_HEADER_SIZE + content_size;
}
uint8 *marshal_allocation_write(uint8 *buffer, size_t content_size, uint type, uint32 allocation_id)
{
	type &= (1 << (8 + 5)) - 1;
	buffer[0] = (uint8)(((type & 31) << 3) | MARSHAL_BTO_ALLOCATION);
	buffer[1] = (uint8)(type >> 5);
	buffer[2] = (uint8)(content_size & 0xFF);
	buffer[3] = (uint8)((content_size >> 8) & 0xFF);
	buffer[4] = (uint8)((content_size >> 16) & 0xFF);
	buffer[5] = (uint8)((content_size >> 24) & 0xFF);
	buffer[6] = (uint8)((content_size >> 32) & 0xFF);
	buffer[7] = (uint8)(allocation_id & 0xFF);
	buffer[8] = (uint8)((allocation_id >> 8) & 0xFF);
	buffer[9] = (uint8)((allocation_id >> 16) & 0xFF);
	buffer[10] = (uint8)((allocation_id >> 24) & 0xFF);
	return &buffer[MARSHAL_PACK_ALLOCATION_HEADER_SIZE];
}

size_t	marshal_enum_pack_header(uint8 *buffer, char name[MARSHAL_ENUM_MAX_NAME_SIZE], uint8 count, boolean orderd, uint type)
{
	size_t i;
	if(orderd)
	{
		buffer[MARSHAL_EML_CONTROL] = MARSHAL_BTO_ENUM_ORDERD;
	}else
	{
		buffer[MARSHAL_EML_CONTROL] = MARSHAL_BTO_ENUM_UNORDERD;
		buffer[MARSHAL_EML_ORDERD] |= type << 4;
	}
	buffer[MARSHAL_EML_COUNT] = count;
	for(i = 0; i < MARSHAL_ENUM_MAX_NAME_SIZE - 1 && name[i] != 0; i++)
		buffer[MARSHAL_EML_NAME + i] = name[i];
	buffer[MARSHAL_EML_NAME + i++] = 0;
	return i + MARSHAL_EML_NAME;
}


size_t	marshal_enum_pack_enum_unorderd(uint8 *buffer, char name[MARSHAL_ENUM_MAX_NAME_SIZE], int64 value)
{
	size_t i;
	memcpy(buffer, &value, sizeof(value));
	for(i = 0; i < MARSHAL_ENUM_MAX_NAME_SIZE - 1 && name[i] != 0; i++)
		buffer[sizeof(value) + i] = name[i];
	buffer[sizeof(value) + i++] = 0;
	return i + sizeof(value);
}

size_t	marshal_enum_pack_enum_orderd(uint8 *buffer, char name[MARSHAL_ENUM_MAX_NAME_SIZE])
{
	size_t i;
	for(i = 0; i < MARSHAL_ENUM_MAX_NAME_SIZE - 1 && name[i] != 0; i++)
		buffer[i] = name[i];
	buffer[i++] = 0;
	return i;
}

void marshal_enum_pack_final_size(uint8 *buffer, size_t size)
{
	buffer[MARSHAL_EML_SIZE_HIGH] = (size >> 8) & 0xFF; 
	buffer[MARSHAL_EML_SIZE_LOW] = size & 0xFF; 
}

char *marshal_enum_unpack_header(uint8 *buffer, uint *type, uint *count, size_t *first_offset)
{
	size_t i;
	*count = (uint)buffer[MARSHAL_EML_COUNT];
	*type = (uint)buffer[MARSHAL_EML_CONTROL] >> 4;
	for(i = 0; buffer[MARSHAL_EML_NAME + i] != 0; i++);
	*first_offset = MARSHAL_EML_NAME + ++i;
	return &buffer[MARSHAL_EML_NAME];
}

char *marshal_enum_unpack_orderd(uint8 *buffer, size_t offset)
{
	return (char *)&buffer[offset];
}

char *marshal_enum_unpack_unorderd(uint8 *buffer, size_t offset, int64 *value)
{
	memcpy(value, &buffer[offset], sizeof(int64));
	return (char *)&buffer[offset + sizeof(int64)];
}

size_t marshal_enum_unpack_orderd_next(uint8 *buffer, size_t offset)
{
	while(buffer[offset] != 0)
		offset++;
	return ++offset;
}

size_t marshal_enum_unpack_unorderd_next(uint8 *buffer, size_t offset)
{
	offset += sizeof(int64);
	while(buffer[offset] != 0)
		offset++;
	return ++offset;
}


boolean marshal_enum_unpack_find(uint8 *buffer, uint id, char name[MARSHAL_ENUM_MAX_NAME_SIZE], int64 *value)
{
	uint i, j;
	if((uint)buffer[MARSHAL_EML_COUNT] <= id)
	{
		char *error = "invalid ID";
		memcpy(name, error, sizeof *error);
		return FALSE;
	}
	if(!(buffer[MARSHAL_EML_ORDERD] & 8))
	{
		if(id != 0)
		{
			for(i = 0; TRUE ; buffer++)
			{
				if(*buffer == 0)
				{
					i++;
					if(i == id)
						break;
				}
			}
		}
		for(i = 0; buffer[i] != 0; i++)
			name[i] = buffer[i];
		name[i] = 0;
		*value = (int64)id;
		return TRUE;
	}else
	{
		if(id != 0)
		{
			buffer += sizeof(int64);
			for(i = 0; TRUE; buffer++)
			{
				if(*buffer == 0)
				{
					i++;
					if(i == id)
						break;
					buffer += sizeof(int64);
				}
			}
		}
		memcpy(value, buffer, sizeof *value);
		for(i = 0; buffer[i] != 0; i++)
			name[i] = buffer[i];
		name[i] = 0;
		*value = (int64)id;
		return TRUE;
	}
}



void marshal_test2()
{
	size_t i, size = 0, offset, division_point;
	uint8 *buffer, *first_member;
	char *text;
	int64 value;
	uint count;
	boolean orderd;
	buffer = malloc(4096);

	uint64 number = 1, add = 1;
/*	printf("size[256] = {");
	for(i = 1; i < 257; i++)
	{
		if(i % 16 == 0 && i != 0)
			add <<= 1;
		printf("%llu, ", number);
		number += add;
	}*/

	
	offset = marshal_enum_pack_header(buffer, "MyEnum", 3, FALSE, MARSHAL_TYPE_INT64);
	offset += marshal_enum_pack_enum_unorderd(&buffer[offset], "hi", 42);
	offset += marshal_enum_pack_enum_unorderd(&buffer[offset], "hello", 7274);
	offset += marshal_enum_pack_enum_unorderd(&buffer[offset], "goodbye", 1138);
	marshal_enum_pack_final_size(buffer, offset);

	offset = marshal_enum_pack_header(buffer, "MyEnum", 3, TRUE, MARSHAL_TYPE_INT64);
	offset += marshal_enum_pack_enum_orderd(&buffer[offset], "hi");
	offset += marshal_enum_pack_enum_orderd(&buffer[offset], "hello");
	offset += marshal_enum_pack_enum_orderd(&buffer[offset], "goodbye");
	marshal_enum_pack_final_size(buffer, offset);


	/*
	if(marshal_enum_unpack_find(buffer, 1, text, &value))
		printf("found a enum with value %lli named %s\n", value, text);
	else
		printf("Error uinable to find enum\n");*/

	

/*

size_t marshal_enum_unpack_next(uint8 *buffer, char name[MARSHAL_ENUM_MAX_NAME_SIZE])
size_t marshal_enum_unpack_next_unorderd(uint8 *buffer, char name[MARSHAL_ENUM_MAX_NAME_SIZE], int64 *value)
boolean marshal_enum_unpack_find(uint8 *buffer, uint id, char name[MARSHAL_ENUM_MAX_NAME_SIZE], int64 *value)
*/


	i = 0;
}

#endif