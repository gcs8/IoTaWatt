#ifdef IOTAWATT_HOST_TEST
#include "host_iotawatt.h"           // host unit tests (Firmware/test/shim)
#include "host_script_deps.h"
#else
#include "IotaWatt.h"
#endif
#include "IotaScript.h"

// Following literals must match enumeration in .h

static const char unitstr_P[][6] PROGMEM = {
                    "Watts",
                    "Volts", 
                    "Amps", 
                    "VA",
                    "VAh", 
                    "Hz", 
                    "Wh", 
                    "kWh", 
                    "PF",
                    "VAR",
                    "VARh",
                    ""
                    };

static const uint8_t unitsPrecision_P[] PROGMEM = { 
                    /*Watts*/ 2,
                    /*Volts*/ 2, 
                    /*Amps*/  3, 
                    /*VA*/    2, 
                    /*VAh*/   4, 
                    /*Hz*/    2, 
                    /*Wh*/    4, 
                    /*kWh*/   7, 
                    /*PF*/    3,
                    /*VAR*/   2,
                    /*VARh*/  4,
                    /*None*/  0 
                    };

static const char opChars_P[] PROGMEM = "=+-*/<>|()";

Script::Script(JsonObject JsonScript)
      :_next(nullptr)
      ,_name(nullptr)
      ,_parm(nullptr)
      ,_constants(nullptr)
      ,_tokens(nullptr)
      ,_units(Watts)
      
    {
      JsonVariant var = JsonScript[F("name")];
      if( ! var.isNull()){
        _name = charstar(jStr(var));
      }
    
      _units = Watts;
      var = JsonScript[F("units")];
      if( ! var.isNull()){
        String unitsStr = jStr(var);
        for(int i=0; i<unitsNone; i++){
          if(strcasecmp_P(unitsStr.c_str(), unitstr_P[i]) == 0){
            _units = (units)i;
            break;
          } 
        }
      }

      var = JsonScript[F("script")];
      if( ! var.isNull()){
        if( ! encodeScript(jStr(var).c_str())){
          log("Script: invalid Script in output %s.", _name);
        }
      }
      if( ! _name){                             // never null: callers strcmp() names
        _name = new char[1];
        _name[0] = 0;
      }
      if( ! _tokens){                           // no "script" (or not an object): evaluates to 0
        encodeScript("");
      }
    }

Script::Script(const char* name, const char* unit, const char* script)
      :_next(nullptr)
      ,_name(nullptr)
      ,_parm(nullptr)
      ,_constants(nullptr)
      ,_tokens(nullptr)
      ,_units(Watts)
       
    {
      _name = charstar(name);

       for(int i=0; i<unitsNone; i++){
          if(strcasecmp_P(unit, unitstr_P[i]) == 0){
            _units = (units)i;
            break;
          } 
        }
        trace(T_Script, 0);
      encodeScript(script);
    }

Script::~Script() {
      delete[] _name;
      delete[] _tokens;
      delete[] _constants;
    }

Script*       Script::next() {return _next;}

const char*   Script::name() {return _name;} 

const __FlashStringHelper* Script::getUnits_P() const {return FPSTR(unitstr_P[_units]);}

void          Script::setParm(void* value) {_parm = value;}

void*         Script::getParm() {return _parm;}

int           Script::precision() {return pgm_read_byte(&unitsPrecision_P[_units]);}

size_t        ScriptSet::count() {return _count;}

Script*       ScriptSet::first() {return _listHead;}  

bool    Script::encodeScript(const char* script){
  trace(T_Script, 5);
  char parseChars[16] = {SCRIPT_CHAR_CONSTANT, SCRIPT_CHAR_INPUT, SCRIPT_CHAR_INTEGRATION, SCRIPT_CHAR_VIRTUAL};
  const char* opChars = &parseChars[4];
  trace(T_Script, 5);
  strcpy_P(&parseChars[4], opChars_P);
  int tokenCount = 0;
  int constantCount = 0;

  // Count the tokens, constants and integrations.

  const char *scan = script;
  trace(T_Script, 5);
  do {
    scan = strpbrk(scan, parseChars);
    if(scan){
      tokenCount++;
      if(*scan == SCRIPT_CHAR_CONSTANT){
        constantCount++;
      }
      if(*scan == SCRIPT_CHAR_INTEGRATION){
        tokenCount++;                           // an integration encodes as two tokens (index, method)
      }
      scan++;
    }
  } while (scan);
  trace(T_Script, 6, tokenCount);
  
  // Allocate storage and encode.
  
  _tokens = new uint8_t[tokenCount + 1];
  _constants = constantCount ? new float[constantCount] : nullptr;
  if(constantCount > 31){                   // constant index is a 5-bit token field (1..31)
    _tokens[0] = opEq;
    return false;
  }
  int j = 0;
  int i = 0;
  int parenDepth = 0;
  while(script[j]){

    // Input operand

    if(script[j] == SCRIPT_CHAR_INPUT){
      char* endptr;
      int n = strtol(&script[j+1], &endptr, 10);
      trace(T_Script, 10, n);
      if(n < 0 || n >= maxInputs){            // 5-bit field; also indexes inputChannel[] and accum1[15]
        _tokens[0] = opEq;
        return false;
      }
      j = endptr - script;
      _tokens[i++] = tokenInput + n;
    } 

    // Constant operand

    else if (script[j] == SCRIPT_CHAR_CONSTANT){
      trace(T_Script, 15);
      _tokens[i++] = tokenConstant + constantCount--;
      char* endptr;
      _constants[constantCount] = strtof(&script[j+1], &endptr);
      j = endptr - script;
    }
   
    // Virtual operand

    else if(script[j] == SCRIPT_CHAR_VIRTUAL){
      char* endptr;
      int n = strtol(&script[j+1], &endptr, 10);
      trace(T_Script, 20, n);
      if(n < 0 || n > 31){                    // B132: a 5-bit detail; tokenVirtual + n wrapped into other tokens
        _tokens[0] = opEq;
        return false;
      }
      j = endptr - script;
      _tokens[i++] = tokenVirtual + n;
    }

    // Integration operand

    else if(script[j] == SCRIPT_CHAR_INTEGRATION){
      trace(T_Script, 25, script[j+1]);
      char method = 'N';
      if(script[j+1] == '+'){
        method = '+';
        j++;
      }
      else if(script[j+1] == '-'){
        method = '-';
        j++;
      }
      int len = strcspn(&script[j + 1], opChars);
      const char* name = &script[j+1];          // compared in place: was memcpy into char[32], no length check
      int index = 0;
      Script* integration = integrations->first();
      while(integration){
        const char* iname = integration->name();
        if(iname && (int)strlen(iname) == len && strncmp(name, iname, len) == 0){
          break;
        }
        integration = integration->next();
        index++;
      }
      if(integration && index > 31){            // integration index is a 5-bit token field
        log("Script: too many integrations to reference %.*s in script %s.", len, name, this->_name);
        integration = nullptr;
      }
      if(integration){
        trace(T_Script, 28, index);
        _tokens[i++] = tokenIntegration + index;
        _tokens[i++] = method;
      }
      else {
        trace(T_Script, 29);
        log("Script: integration %.*s not defined in script %s.", len, name, this->_name);
        _tokens[i++] = tokenConstant;
      }
      j += len + 1;
    }

    // Operator

    else if(strchr(opChars, script[j])){
      trace(T_Script, 30);
      char op = script[j++];
      if(op == '(' && ++parenDepth > MAX_PAREN_DEPTH){      // B132: the evaluator recurses once per '(' on the
        log("Script: more than %d nested parentheses in script %s.", MAX_PAREN_DEPTH, this->_name);   // 4 KB stack
        _tokens[0] = opEq;
        return false;
      }
      if(op == ')') parenDepth -= parenDepth ? 1 : 0;
      _tokens[i++] = tokenOperator + strchr(opChars, op) - opChars;
    }

    // invalid token/script

    else {
      _tokens[0] = opEq;
      return false;
    }
  }
  _tokens[i] = 0;
  return true;
}

double  Script::run(IotaLogRecord* oldRec, IotaLogRecord* newRec, const char* overideUnits){
        for(int i=0; i<unitsNone; i++){
          if(strcasecmp_P(overideUnits, unitstr_P[i]) == 0){
            return run(oldRec, newRec, (units) i);
          } 
        }
        return 0;
}

double  Script::run(IotaLogRecord* oldRec, IotaLogRecord* newRec){
        return run(oldRec, newRec, _units);
}

double Script::runInput(uint8_t input, IotaLogRecord* oldRec, IotaLogRecord* newRec, units Units){
  if(input >= maxInputs) return NAN;
  double elapsedHours = 1.0;
  if(oldRec){
    elapsedHours = newRec->logHours - oldRec->logHours;
    if(!isfinite(elapsedHours) || elapsedHours <= 0) return NAN;
  }

  double result;
  switch (Units)
  {
    case Watts:
      result = 0.0 + ((newRec->accum1[input] - (oldRec ? oldRec->accum1[input] : 0)) / elapsedHours);
      break;

    case Volts: {
      int vchannel = inputChannel[input]->_vchannel;
      result = 0.0 + (((newRec->accum1[vchannel] - (oldRec ? oldRec->accum1[vchannel] : 0)) * inputChannel[input]->_vmult) / elapsedHours);
      break;
    }

    case Amps: {
      int vchannel = inputChannel[input]->_vchannel;
      double v = ((newRec->accum1[vchannel] - (oldRec ? oldRec->accum1[vchannel] : 0)) * inputChannel[input]->_vmult) / elapsedHours;
      if (v != 0.0) {
        double va = (newRec->accum2[input] - (oldRec ? oldRec->accum2[input] : 0)) / elapsedHours;
        result = 0.0 + (va / v);
      } else {
        result = 0.0 + v;
      }
      break;
    }

    case Hz: {
      int vchannel = inputChannel[input]->_vchannel;
      result = 0.0 + ((newRec->accum2[vchannel] - (oldRec ? oldRec->accum2[vchannel] : 0)) / elapsedHours);
      break;
    }

    case Wh:
      result = 0.0 + (newRec->accum1[input] - (oldRec ? oldRec->accum1[input] : 0));
      break;

    case kWh: {
      double wh = 0.0 + (newRec->accum1[input] - (oldRec ? oldRec->accum1[input] : 0));
      if(!isfinite(wh)) return NAN;
      result = wh / 1000.0;
      break;
    }

    case VAR: {
      double va = (newRec->accum2[input] - (oldRec ? oldRec->accum2[input] : 0)) / elapsedHours;
      double watts = (newRec->accum1[input] - (oldRec ? oldRec->accum1[input] : 0)) / elapsedHours;
      double squared = va * va - watts * watts;
      if(!isfinite(squared)) return NAN;
      result = 0.0 + (squared < 0 ? 0 : sqrt(squared));
      break;
    }

    case VARh: {
      double vah = newRec->accum2[input] - (oldRec ? oldRec->accum2[input] : 0);
      double wh = newRec->accum1[input] - (oldRec ? oldRec->accum1[input] : 0);
      double squared = vah * vah - wh * wh;
      if(!isfinite(squared)) return NAN;
      result = 0.0 + (squared < 0 ? 0 : sqrt(squared));
      break;
    }

    case VA: {
      double va = (newRec->accum2[input] - (oldRec ? oldRec->accum2[input] : 0)) / elapsedHours;
      double watts = (newRec->accum1[input] - (oldRec ? oldRec->accum1[input] : 0)) / elapsedHours;
      double squared = va * va - watts * watts;
      if(!isfinite(squared)) return NAN;
      double var = 0.0 + (squared < 0 ? 0 : sqrt(squared));
      double w = 0.0 + watts;
      if(!isfinite(var) || !isfinite(w)) return NAN;
      result = sqrt(var * var + w * w);
      break;
    }

    case VAh: {
      double vah = newRec->accum2[input] - (oldRec ? oldRec->accum2[input] : 0);
      double wh = newRec->accum1[input] - (oldRec ? oldRec->accum1[input] : 0);
      double squared = vah * vah - wh * wh;
      if(!isfinite(squared)) return NAN;
      double varh = 0.0 + (squared < 0 ? 0 : sqrt(squared));
      double w = 0.0 + wh;
      if(!isfinite(varh) || !isfinite(w)) return NAN;
      result = sqrt(varh * varh + w * w);
      break;
    }

    case PF: {
      double watts = 0.0 + ((newRec->accum1[input] - (oldRec ? oldRec->accum1[input] : 0)) / elapsedHours);
      if(!isfinite(watts)) watts = NAN;
      double va = 0.0 + ((newRec->accum2[input] - (oldRec ? oldRec->accum2[input] : 0)) / elapsedHours);
      if(!isfinite(va)) va = NAN;
      result = va == 0 && isfinite(watts) ? 0 : watts / va;
      break;
    }

    default:
      result = 0.0;
      break;
  }

  return isfinite(result) ? result : NAN;
}

double Script::run(IotaLogRecord* oldRec, IotaLogRecord* newRec, units Units){
  trace(T_Script, T_ScriptRun);
  double result = evaluate(_tokens, oldRec, newRec, Units);
  trace(T_Script, T_ScriptDone);
  return result;
}

// Integrate the whole power expression once: offsets are watts, factors are scalars.
double Script::integrateWh(IotaLogRecord* oldRec, IotaLogRecord* newRec){
  double hours = newRec->logHours - oldRec->logHours;
  if(hours == 0) return 0; // catch-up can repeat a boundary without more logged time
  if(!isfinite(hours) || hours < 0) return NAN;
  uint8_t* tokens = _tokens;
  return runRecursive(&tokens, oldRec, newRec, IntegratorWatts) * hours;
}

double Script::totalWh(IotaLogRecord* record){
  uint8_t* tokens = _tokens;
  return runRecursive(&tokens, nullptr, record, WhTotal);
}

double Script::evaluate(uint8_t* tokens, IotaLogRecord* oldRec, IotaLogRecord* newRec, units Units){
  if(oldRec){
    double hours = newRec->logHours - oldRec->logHours;
    if(!isfinite(hours) || hours <= 0) return NAN;
    // Offsets are watts, not Wh per group. Leave literal-free scripts on
    // the original Wh path, including their rounding and order of operations.
    if(_units == Watts && _constants && (Units == Wh || Units == kWh)){
      double wh = runRecursive(&tokens, oldRec, newRec, GroupWatts) * hours;
      if(!isfinite(wh)) return NAN;
      return Units == Wh ? wh : wh / 1000.0;
    }
  }
  double result;

  switch (Units)
  {
  case Watts:
  case Volts:
  case Amps:
  case Hz:
  case Wh:
  case VAR:
  case VARh:
    result = runRecursive(&tokens, oldRec, newRec, Units);
    break;

  case PF:
  case VA:
  {
    // A single input retains its measured PF, including noise near unity.
    if(Units == PF && (*tokens & TOKEN_TYPE_MASK) == tokenInput && tokens[1] == opEq){
      return runInput(*tokens & ~TOKEN_TYPE_MASK, oldRec, newRec, PF);
    }
    double var = runRecursive(&tokens, oldRec, newRec, VAR);
    double watts = runRecursive(&tokens, oldRec, newRec, Watts);
    result = sqrt(var * var + watts * watts);
    if(Units == PF){
      if(!isfinite(result)) return NAN;
      result = result == 0 ? 0 : watts / result;
    }
    break;
          }
          
          case VAh:
          {
            double varh = runRecursive(&tokens, oldRec, newRec, VARh); 
            double wh = runRecursive(&tokens, oldRec, newRec, Wh);
            result = sqrt(varh * varh + wh * wh);
            break;
          }

          case kWh:
            result = runRecursive(&tokens, oldRec, newRec, Wh) / 1000.0; 
            break;

          default:
            result = 0.0;
        }
        
        return isfinite(result) ? result : NAN;
                
}

double  Script::runRecursive(uint8_t** tokens, IotaLogRecord* oldRec, IotaLogRecord* newRec, units Units){
  double elapsedHours = 1.0;
  if(oldRec){
    elapsedHours = newRec->logHours - oldRec->logHours;
  }
  double result = 0.0;
  double operand = 0.0;
  uint8_t pendingOp = opAdd;
  int vchannel;
  uint8_t *token = *tokens;
  do
  {
    uint8_t tokenType = *token & TOKEN_TYPE_MASK;
    uint8_t tokenDetail = *token & ~TOKEN_TYPE_MASK;
    switch (tokenType)
    {
      case tokenOperator:

        switch (tokenDetail)
        {
          case opAdd:
          case opSub:
          case opMult:
          case opDiv:
          case opMin:
          case opMax:
            result = operate(result, pendingOp, operand);
            if(!isfinite(result)) return NAN;
            pendingOp = *token;
            operand = 0;
            if (tokenDetail == opDiv || tokenDetail == opMult)
              operand = 1;
            break;

          case opAbs:
            if (operand < 0)
              operand = 0 - operand;
            break;

          case opPush:
            token++;
            operand = runRecursive(&token, oldRec, newRec, Units);
            break;

          case opPop:
            *tokens = token;
            return operate(result, pendingOp, operand);

          case opEq:
            return operate(result, pendingOp, operand);
        } // switch (tokenDetail)
        break;

      case tokenConstant:
        if(tokenDetail){
          operand = _constants[tokenDetail - 1];
        }
        else {
          operand = 0;
        }
        break;

      case tokenInput:
      {
        int input = *token & ~TOKEN_TYPE_MASK;
        switch (Units)
        {

          case GroupWatts:
          case Watts:
          case IntegratorWatts:
            operand = (newRec->accum1[input] - (oldRec ? oldRec->accum1[input] : 0)) / elapsedHours;
            break;

          case Volts:
            vchannel = inputChannel[input]->_vchannel;
            operand = ((newRec->accum1[vchannel] - (oldRec ? oldRec->accum1[vchannel] : 0)) * inputChannel[input]->_vmult) / elapsedHours;
            break;

          case Amps:
          {
            double va = (newRec->accum2[input] - (oldRec ? oldRec->accum2[input] : 0)) / elapsedHours;
            vchannel = inputChannel[input]->_vchannel;
            operand = ((newRec->accum1[vchannel] - (oldRec ? oldRec->accum1[vchannel] : 0)) * inputChannel[input]->_vmult) / elapsedHours;
            if (operand != 0.0)
            {
              operand = va / operand;
            }
            break;
          }

          case VA:
            operand = (newRec->accum2[input] - (oldRec ? oldRec->accum2[input] : 0)) / elapsedHours;
            break;

          case VAh:
            operand = newRec->accum2[input] - (oldRec ? oldRec->accum2[input] : 0);
            break;

          case Hz:
            vchannel = inputChannel[input]->_vchannel;
            operand = (newRec->accum2[vchannel] - (oldRec ? oldRec->accum2[vchannel] : 0)) / elapsedHours;
            break;

          case WhTotal:
          case Wh:
            operand = newRec->accum1[input] - (oldRec ? oldRec->accum1[input] : 0);
            break;

          case VAR:
          {
            double va = (newRec->accum2[input] - (oldRec ? oldRec->accum2[input] : 0)) / elapsedHours;
            double watts = (newRec->accum1[input] - (oldRec ? oldRec->accum1[input] : 0)) / elapsedHours;
            double squared = va * va - watts * watts;
            if(!isfinite(squared)) return NAN;
            operand = squared < 0 ? 0 : sqrt(squared); // measurement noise near unity PF
            break;
          }

          case VARh:
          {
            double vah = newRec->accum2[input] - (oldRec ? oldRec->accum2[input] : 0);
            double wh = newRec->accum1[input] - (oldRec ? oldRec->accum1[input] : 0);
            double squared = vah * vah - wh * wh;
            if(!isfinite(squared)) return NAN;
            operand = squared < 0 ? 0 : sqrt(squared);
            break;
          }

          default:
            operand = 0.0;
            break;
             
        } // switch (units)
        break;
      }

      case tokenVirtual:
      {
        operand = 0;
        if (tokenDetail == 0 && simsolar)
        {
          if (oldRec) {
            double elapsed = newRec->logHours - oldRec->logHours;
            operand = simsolar->energy(localTime(oldRec->UNIXtime), localTime(newRec->UNIXtime)) * elapsed / (double(newRec->UNIXtime - oldRec->UNIXtime) / 3600);
            if(Units == Watts){
              operand /= double(newRec->UNIXtime - oldRec->UNIXtime) / 3600;
            }
            // The simulated Wh above already exclude unlogged time.
            if(Units == IntegratorWatts) operand /= elapsed;
          }
          else {
            operand = simsolar->power(localTime(newRec->UNIXtime));
          }
        }
        if(Units == GroupWatts) operand /= elapsedHours;
        break;
      }

      case tokenIntegration:
      {
        trace(T_Script, T_ScriptRun);
        int index = tokenDetail;
        Script *integration = integrations->first();
        while (index && integration)
        {
          integration = integration->next();
          index--;
        }
        if (!integration)
        {
          trace(T_Script, T_ScriptRun);
          return 0;
        }
        integrator *_integrator = (integrator *)(integration->getParm());
        char method = *(++token);

        // Integrator Watts may cover only part of the group. Divide actual
        // Wh by the same hours we multiply by after evaluation.
        trace(T_Script, T_ScriptRun);
        operand = _integrator->run(oldRec, newRec, Units == GroupWatts ? Wh : Units, method);
        if(Units == GroupWatts) operand /= elapsedHours;
        // Integrators record real energy only. Keep unavailable readings missing.
        if((Units == VAR || Units == VARh) && isfinite(operand)) operand = 0;
        trace(T_Script, T_ScriptRun);
        break;
      }
    } // switch (tokenType)

    if(!isfinite(operand)) return NAN;

  } while(*token++);
  return 0;
}

double    Script::operate(double result, uint8_t token, double operand){
        switch (token) {
          case opAdd:  return result + operand;
          case opSub:  return result - operand;
          case opMult: return result * operand;
          case opDiv:  return operand == 0 ? 0 : result / operand;
          case opMin:  return result < operand ? result : operand;
          case opMax:  return result > operand ? result : operand;
          default:     return 0;        
        }
}

Script* ScriptSet::script(const char *name){
  Script *script = _listHead;
  while (script) {
    if(strcmp(script->name(), name) == 0){
      return script;
    }
    script = script->next();
  }
  return nullptr;
}

          // Sort the Scripts in the set
          // Uses callback comparison
          // Simple bubble sort

void  ScriptSet::sort(std::function<int(Script*, Script*)> scriptCompare){
  if(_count < 2) return;                    // nothing to sort; --count below assumes >= 1
  int count = _count;
  while(--count){
    Script* link = nullptr;
    Script* a = _listHead;
    Script* b = a->_next;
    for(int i=0; i<count; i++){
      int comp = scriptCompare(a, b);
      if( comp > 0){
        a->_next = b->_next;
        b->_next = a;
        if(link){
          link->_next = b;
        } else {
          _listHead = b;
        }
        link = b;
      } else {
        link = a;
      }
      a = link->_next;
      b = a->_next;
    }
  }
}
